#include "addons/keyboard_host_listener.h"
#include "drivermanager.h"
#include "storagemanager.h"
#include "class/hid/hid_host.h"
#include <algorithm>

#define DEV_ADDR_NONE 0xFF
#define MOUSE_SCALE_FACTOR (GAMEPAD_JOYSTICK_MID / 127)
#define GAMEPAD_JOYSTICK_MIN_I32 static_cast<int32_t>(GAMEPAD_JOYSTICK_MIN)
#define GAMEPAD_JOYSTICK_MAX_I32 static_cast<int32_t>(GAMEPAD_JOYSTICK_MAX)
// Mouse-aim: direct velocity mapping (deflection tracks current mouse speed, no
// momentum/accumulation) run through a light low-pass to remove jank. Feels like
// a mouse, not a stick. ponytail: tune gain via mouseSensitivity in webconfig;
// SMOOTH_MS (filter/return-to-center time constant) needs a reflash to change.
#define MOUSE_VEL_GAIN_BASE 3000.0f
#define MOUSE_VEL_SMOOTH_MS 25.0f

void KeyboardHostListener::setup() {
  const KeyboardHostOptions& keyboardHostOptions = Storage::getInstance().getAddonOptions().keyboardHostOptions;
  const KeyboardMapping& keyboardMapping = keyboardHostOptions.mapping;

  _keyboard_host_mapDpadUp.setMask(GAMEPAD_MASK_UP);
  _keyboard_host_mapDpadDown.setMask(GAMEPAD_MASK_DOWN);
  _keyboard_host_mapDpadLeft.setMask(GAMEPAD_MASK_LEFT);
  _keyboard_host_mapDpadRight.setMask(GAMEPAD_MASK_RIGHT);
  _keyboard_host_mapButtonB1.setMask(GAMEPAD_MASK_B1);
  _keyboard_host_mapButtonB2.setMask(GAMEPAD_MASK_B2);
  _keyboard_host_mapButtonB3.setMask(GAMEPAD_MASK_B3);
  _keyboard_host_mapButtonB4.setMask(GAMEPAD_MASK_B4);
  _keyboard_host_mapButtonL1.setMask(GAMEPAD_MASK_L1);
  _keyboard_host_mapButtonR1.setMask(GAMEPAD_MASK_R1);
  _keyboard_host_mapButtonL2.setMask(GAMEPAD_MASK_L2);
  _keyboard_host_mapButtonR2.setMask(GAMEPAD_MASK_R2);
  _keyboard_host_mapButtonS1.setMask(GAMEPAD_MASK_S1);
  _keyboard_host_mapButtonS2.setMask(GAMEPAD_MASK_S2);
  _keyboard_host_mapButtonL3.setMask(GAMEPAD_MASK_L3);
  _keyboard_host_mapButtonR3.setMask(GAMEPAD_MASK_R3);
  _keyboard_host_mapButtonA1.setMask(GAMEPAD_MASK_A1);
  _keyboard_host_mapButtonA2.setMask(GAMEPAD_MASK_A2);
  _keyboard_host_mapDpadUp.setKey(keyboardMapping.keyDpadUp);
  _keyboard_host_mapDpadDown.setKey(keyboardMapping.keyDpadDown);
  _keyboard_host_mapDpadLeft.setKey(keyboardMapping.keyDpadLeft);
  _keyboard_host_mapDpadRight.setKey(keyboardMapping.keyDpadRight);
  _keyboard_host_mapButtonB1.setKey(keyboardMapping.keyButtonB1);
  _keyboard_host_mapButtonB2.setKey(keyboardMapping.keyButtonB2);
  _keyboard_host_mapButtonR2.setKey(keyboardMapping.keyButtonR2);
  _keyboard_host_mapButtonL2.setKey(keyboardMapping.keyButtonL2);
  _keyboard_host_mapButtonB3.setKey(keyboardMapping.keyButtonB3);
  _keyboard_host_mapButtonB4.setKey(keyboardMapping.keyButtonB4);
  _keyboard_host_mapButtonR1.setKey(keyboardMapping.keyButtonR1);
  _keyboard_host_mapButtonL1.setKey(keyboardMapping.keyButtonL1);
  _keyboard_host_mapButtonS1.setKey(keyboardMapping.keyButtonS1);
  _keyboard_host_mapButtonS2.setKey(keyboardMapping.keyButtonS2);
  _keyboard_host_mapButtonL3.setKey(keyboardMapping.keyButtonL3);
  _keyboard_host_mapButtonR3.setKey(keyboardMapping.keyButtonR3);
  _keyboard_host_mapButtonA1.setKey(keyboardMapping.keyButtonA1);
  _keyboard_host_mapButtonA2.setKey(keyboardMapping.keyButtonA2);
  _keyboard_host_mapButtonA3.setKey(keyboardMapping.keyButtonA3);
  _keyboard_host_mapButtonA4.setKey(keyboardMapping.keyButtonA4);

  mouseLeftMapping = keyboardHostOptions.mouseLeft;
  mouseMiddleMapping = keyboardHostOptions.mouseMiddle;
  mouseRightMapping = keyboardHostOptions.mouseRight;
  mouseSensitivity = keyboardHostOptions.mouseSensitivity;
  mouseMovementMode = keyboardHostOptions.movementMode;
  mouseSensitivityScale = mouseSensitivity / 10.0f;
  mouseResetMS = 16;
  mouseResetNextTimer = 0;

  joystickMid = DriverManager::getInstance().getDriver() != nullptr ?
      DriverManager::getInstance().getDriver()->GetJoystickMidValue() : GAMEPAD_JOYSTICK_MID;

  _keyboard_host_mounted = false;
  _keyboard_dev_addr = DEV_ADDR_NONE;
  _keyboard_instance = 0;

  _mouse_host_mounted = false;
  _mouse_dev_addr = DEV_ADDR_NONE;
  _mouse_instance = 0;

  mouseX = 0;
  mouseY = 0;
  mouseZ = 0;
  mouseActive = false;
  _mouse_report_parsed = false;
  mousePendingX = 0.0f;
  mousePendingY = 0.0f;
  mouseVelX = 0.0f;
  mouseVelY = 0.0f;
  mouseAimLastMs = 0;
}

void KeyboardHostListener::process() {
  Gamepad *gamepad = Storage::getInstance().GetGamepad();
  if (_keyboard_host_mounted == true || _mouse_host_mounted == true) {
    gamepad->state.dpad     |= _keyboard_host_state.dpad;
    gamepad->state.buttons  |= _keyboard_host_state.buttons;
    gamepad->state.lx       = _keyboard_host_state.lx;
    gamepad->state.ly       = _keyboard_host_state.ly;
    gamepad->state.rx       = _keyboard_host_state.rx;
    gamepad->state.ry       = _keyboard_host_state.ry;
    if (!gamepad->hasAnalogTriggers) {
        gamepad->state.lt       |= _keyboard_host_state.lt;
        gamepad->state.rt       |= _keyboard_host_state.rt;
    }
  }

  if ( _mouse_host_mounted == true ) {
    gamepad->auxState.sensors.mouse.active = mouseActive;

    if ( mouseActive == true ) {
        gamepad->auxState.sensors.mouse.active = true;
        gamepad->auxState.sensors.mouse.x = mouseX;
        gamepad->auxState.sensors.mouse.y = mouseY;
        gamepad->auxState.sensors.mouse.z = mouseZ;
        mouseActive = false;
    }

    // Direct velocity mapping: deflection follows current mouse speed (counts/ms)
    // low-passed over MOUSE_VEL_SMOOTH_MS. No accumulation, so it tracks the mouse
    // and glides back to center the moment you stop -- mouse feel, de-janked.
    uint32_t now = getMillis();
    uint32_t dt = now - mouseAimLastMs;
    mouseAimLastMs = now;
    if (dt == 0) dt = 1;
    if (dt > 100) dt = 100;
    float rateX = mousePendingX / (float)dt;
    float rateY = mousePendingY / (float)dt;
    mousePendingX = 0.0f;
    mousePendingY = 0.0f;
    float alpha = (float)dt / ((float)dt + MOUSE_VEL_SMOOTH_MS);
    mouseVelX += (rateX - mouseVelX) * alpha;
    mouseVelY += (rateY - mouseVelY) * alpha;
    if (mouseVelX > -0.0005f && mouseVelX < 0.0005f) mouseVelX = 0.0f;
    if (mouseVelY > -0.0005f && mouseVelY < 0.0005f) mouseVelY = 0.0f;

    float gain = mouseSensitivityScale * MOUSE_VEL_GAIN_BASE;
    float lim = (float)(GAMEPAD_JOYSTICK_MAX - joystickMid);
    float ax = std::clamp(mouseVelX * gain, -lim, lim);
    float ay = std::clamp(mouseVelY * gain, -lim, lim);
    uint16_t vx = (uint16_t)(joystickMid + ax);
    uint16_t vy = (uint16_t)(joystickMid + ay);
    if (mouseMovementMode == MOUSE_MOVEMENT_RIGHT_ANALOG) {
        _keyboard_host_state.rx = vx;
        _keyboard_host_state.ry = vy;
        gamepad->state.rx = vx;
        gamepad->state.ry = vy;
    } else if (mouseMovementMode == MOUSE_MOVEMENT_LEFT_ANALOG) {
        _keyboard_host_state.lx = vx;
        _keyboard_host_state.ly = vy;
        gamepad->state.lx = vx;
        gamepad->state.ly = vy;
    }
  }
}

void KeyboardHostListener::mount(uint8_t dev_addr, uint8_t instance, uint8_t const* desc_report, uint16_t desc_len) {
    // Interface protocol (hid_interface_protocol_enum_t)
    uint8_t const itf_protocol = tuh_hid_interface_protocol(dev_addr, instance);

    // tuh_hid_report_received_cb() will be invoked when report is available
    if (_keyboard_host_mounted == false && itf_protocol == HID_ITF_PROTOCOL_KEYBOARD) {
        _keyboard_host_mounted = true;
        _keyboard_dev_addr = dev_addr;
        _keyboard_instance = instance;
    } else if (_mouse_host_mounted == false && itf_protocol == HID_ITF_PROTOCOL_MOUSE) {
        Gamepad *gamepad = Storage::getInstance().GetGamepad();
        gamepad->auxState.sensors.mouse.enabled = true;
        _mouse_host_mounted = true;
        _mouse_dev_addr = dev_addr;
        _mouse_instance = instance;
        // Parse the report descriptor to find the real X/Y/wheel field offsets.
        // Gaming mice (Razer et al.) report 16-bit motion in a vendor layout the
        // fixed boot-mouse struct can't read, and ignore Set_Protocol(BOOT).
        parse_mouse_descriptor(desc_report, desc_len);
    }
}

void KeyboardHostListener::unmount(uint8_t dev_addr) {
    if ( _keyboard_host_mounted == true && _keyboard_dev_addr == dev_addr ) {
        _keyboard_host_mounted = false;
        _keyboard_dev_addr = DEV_ADDR_NONE;
        _keyboard_instance = 0;
    } else if ( _mouse_host_mounted == true && _mouse_dev_addr == dev_addr ) {
        Gamepad *gamepad = Storage::getInstance().GetGamepad();
        gamepad->auxState.sensors.mouse.enabled = false;
        _mouse_host_mounted = false;
        _mouse_dev_addr = DEV_ADDR_NONE;
        _mouse_instance = 0;
    }
}

void KeyboardHostListener::report_received(uint8_t dev_addr, uint8_t instance, uint8_t const* report, uint16_t len){
  // do nothing if we haven't mounted
if ( _keyboard_host_mounted == false && _mouse_host_mounted == false )
    return;

  // tuh_hid_report_received_cb() will be invoked when report is available
  if ( _keyboard_host_mounted == true && _keyboard_dev_addr == dev_addr && _keyboard_instance == instance ) {
    process_kbd_report(dev_addr, (hid_keyboard_report_t const*) report );
  } else if ( _mouse_host_mounted == true && _mouse_dev_addr == dev_addr && _mouse_instance == instance) {
    process_mouse_report(dev_addr, report, len );
  }
}

uint8_t KeyboardHostListener::getKeycodeFromModifier(uint8_t modifier) {
	switch (modifier) {
	  case KEYBOARD_MODIFIER_LEFTCTRL   : return HID_KEY_CONTROL_LEFT ;
	  case KEYBOARD_MODIFIER_LEFTSHIFT  : return HID_KEY_SHIFT_LEFT   ;
	  case KEYBOARD_MODIFIER_LEFTALT    : return HID_KEY_ALT_LEFT     ;
	  case KEYBOARD_MODIFIER_LEFTGUI    : return HID_KEY_GUI_LEFT     ;
	  case KEYBOARD_MODIFIER_RIGHTCTRL  : return HID_KEY_CONTROL_RIGHT;
	  case KEYBOARD_MODIFIER_RIGHTSHIFT : return HID_KEY_SHIFT_RIGHT  ;
	  case KEYBOARD_MODIFIER_RIGHTALT   : return HID_KEY_ALT_RIGHT    ;
	  case KEYBOARD_MODIFIER_RIGHTGUI   : return HID_KEY_GUI_RIGHT    ;
	}

	return 0;
}

void KeyboardHostListener::preprocess_report()
{
  _keyboard_host_state.buttons = 0;
  // --- preprocess only select analog movements --- // (by Pelsin)
  if (mouseMovementMode == MOUSE_MOVEMENT_LEFT_ANALOG) {
    _keyboard_host_state.lx = joystickMid;
    _keyboard_host_state.ly = joystickMid;
  } else if (mouseMovementMode == MOUSE_MOVEMENT_RIGHT_ANALOG) {
    _keyboard_host_state.rx = joystickMid;
    _keyboard_host_state.ry = joystickMid;
  } else {
    _keyboard_host_state.lx = joystickMid;
    _keyboard_host_state.ly = joystickMid;
    _keyboard_host_state.rx = joystickMid;
    _keyboard_host_state.ry = joystickMid;
  }
  _keyboard_host_state.lt = 0;
  _keyboard_host_state.rt = 0;
}

// convert hid keycode to ascii and print via usb device CDC (ignore non-printable)
void KeyboardHostListener::process_kbd_report(uint8_t dev_addr, hid_keyboard_report_t const *report)
{
  preprocess_report();
  // move this preprocess dpad reset only to kbd_report (so as to not have it run on mouse input, by Fran89)
  _keyboard_host_state.dpad = 0;

  // make this 13 instead of 7 to include modifier bitfields from hid_keyboard_modifier_bm_t
  for(uint8_t i=0; i<13; i++)
  {
    uint8_t keycode = 0;
    if (i < 6) {
        // process keycodes normally
        keycode = report->keycode[i];
    } else {
        // keycode modifiers are bitfields, so the old getKeycodeFromModifier switch approach doesn't work
        // keycode = getKeycodeFromModifier(report->modifier);
        // new approach masks the modifier bit to determine which keys are pressed
        keycode = getKeycodeFromModifier(report->modifier & (1 << (i - 6)));
    }
    if ( keycode )
    {
      _keyboard_host_state.dpad |=
            ((keycode == _keyboard_host_mapDpadUp.key)    ? _keyboard_host_mapDpadUp.buttonMask : _keyboard_host_state.dpad)
          | ((keycode == _keyboard_host_mapDpadDown.key)  ? _keyboard_host_mapDpadDown.buttonMask : _keyboard_host_state.dpad)
          | ((keycode == _keyboard_host_mapDpadLeft.key)  ? _keyboard_host_mapDpadLeft.buttonMask  : _keyboard_host_state.dpad)
          | ((keycode == _keyboard_host_mapDpadRight.key) ? _keyboard_host_mapDpadRight.buttonMask : _keyboard_host_state.dpad)
        ;

        _keyboard_host_state.buttons |=
            ((keycode == _keyboard_host_mapButtonB1.key)  ? _keyboard_host_mapButtonB1.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonB2.key)  ? _keyboard_host_mapButtonB2.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonB3.key)  ? _keyboard_host_mapButtonB3.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonB4.key)  ? _keyboard_host_mapButtonB4.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonL1.key)  ? _keyboard_host_mapButtonL1.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonR1.key)  ? _keyboard_host_mapButtonR1.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonL2.key)  ? _keyboard_host_mapButtonL2.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonR2.key)  ? _keyboard_host_mapButtonR2.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonS1.key)  ? _keyboard_host_mapButtonS1.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonS2.key)  ? _keyboard_host_mapButtonS2.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonL3.key)  ? _keyboard_host_mapButtonL3.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonR3.key)  ? _keyboard_host_mapButtonR3.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonA1.key)  ? _keyboard_host_mapButtonA1.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonA2.key)  ? _keyboard_host_mapButtonA2.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonA3.key)  ? _keyboard_host_mapButtonA3.buttonMask  : _keyboard_host_state.buttons)
          | ((keycode == _keyboard_host_mapButtonA4.key)  ? _keyboard_host_mapButtonA4.buttonMask  : _keyboard_host_state.buttons)
        ;
    }
  }
}

uint16_t KeyboardHostListener::scaleMouseToJoystick(int8_t mouseVal) {
  int32_t result = joystickMid + (int32_t)mouseVal * mouseSensitivityScale * MOUSE_SCALE_FACTOR;
  return std::clamp(result, GAMEPAD_JOYSTICK_MIN_I32, GAMEPAD_JOYSTICK_MAX_I32);
}

// Reads a little-endian bitfield from the report and sign-extends if needed.
int32_t KeyboardHostListener::extract_mouse_field(uint8_t const *report, uint16_t len, uint16_t bitOffset, uint8_t bitSize, bool isSigned) {
  uint32_t val = 0;
  for (uint8_t b = 0; b < bitSize && b < 32; b++) {
    uint16_t bit = bitOffset + b;
    if ((bit >> 3) >= len) break;
    if (report[bit >> 3] & (1u << (bit & 7))) val |= (1u << b);
  }
  if (isSigned && bitSize < 32 && (val & (1u << (bitSize - 1)))) {
    val |= ~((1u << bitSize) - 1);  // sign extend
  }
  return (int32_t)val;
}

// Minimal HID report descriptor walker: records the bit offset/size of the
// Generic Desktop X (0x30), Y (0x31) and Wheel (0x38) usages in the mouse's
// Input report. Only Input items advance the bit cursor.
void KeyboardHostListener::parse_mouse_descriptor(uint8_t const *desc, uint16_t len) {
  _mouse_report_parsed = false;
  _mouse_report_id = 0;
  _mouse_x_size = _mouse_y_size = _mouse_wheel_size = 0;

  uint32_t usagePage = 0, reportSize = 0, reportCount = 0;
  int32_t  logicalMin = 0;
  uint8_t  reportId = 0;
  uint16_t bitPos = 0;
  uint32_t usages[16]; uint8_t usageCount = 0;
  uint32_t usageMin = 0; bool haveRange = false;

  uint16_t i = 0;
  while (i < len) {
    uint8_t prefix = desc[i++];
    if (prefix == 0xFE) break;  // long item: unsupported, stop
    uint8_t bSize = prefix & 0x03; if (bSize == 3) bSize = 4;
    uint8_t bType = (prefix >> 2) & 0x03;
    uint8_t bTag  = (prefix >> 4) & 0x0F;
    uint32_t data = 0;
    for (uint8_t k = 0; k < bSize && (i + k) < len; k++) data |= (uint32_t)desc[i + k] << (8 * k);
    int32_t sdata = (int32_t)data;
    if (bSize == 1 && (data & 0x80)) sdata = (int8_t)data;
    else if (bSize == 2 && (data & 0x8000)) sdata = (int16_t)data;
    i += bSize;

    if (bType == 0) {            // Main
      if (bTag == 0x08) {        // Input
        bool isConst = data & 0x01;
        bool isVar   = data & 0x02;
        if (!isConst && isVar && usagePage == 0x01) {
          for (uint32_t f = 0; f < reportCount; f++) {
            uint32_t usage = haveRange ? (usageMin + f)
                           : (f < usageCount ? usages[f] : 0);
            uint16_t off = bitPos + f * reportSize;
            if (usage == 0x30) { _mouse_x_offset = off; _mouse_x_size = reportSize; _mouse_x_signed = (logicalMin < 0); _mouse_report_id = reportId; }
            else if (usage == 0x31) { _mouse_y_offset = off; _mouse_y_size = reportSize; _mouse_y_signed = (logicalMin < 0); }
            else if (usage == 0x38) { _mouse_wheel_offset = off; _mouse_wheel_size = reportSize; }
          }
        }
        bitPos += reportSize * reportCount;
        usageCount = 0; haveRange = false;
      } else if (bTag == 0x09 || bTag == 0x0B) {  // Output / Feature: consume locals only
        usageCount = 0; haveRange = false;
      }
      // Collection (0x0A) / End Collection (0x0C): nothing
    } else if (bType == 1) {     // Global
      switch (bTag) {
        case 0x00: usagePage = data; break;
        case 0x01: logicalMin = sdata; break;
        case 0x07: reportSize = data; break;
        case 0x08: reportId = data; bitPos = 8; break;  // report id byte precedes fields
        case 0x09: reportCount = data; break;
      }
    } else if (bType == 2) {     // Local
      switch (bTag) {
        case 0x00: if (usageCount < 16) usages[usageCount++] = data; break;
        case 0x01: usageMin = data; haveRange = true; break;
      }
    }
  }
  if (_mouse_x_size && _mouse_y_size) _mouse_report_parsed = true;
}

void KeyboardHostListener::process_mouse_report(uint8_t dev_addr, uint8_t const * report, uint16_t len)
{
  if (len == 0) return;
  preprocess_report();
  const hid_mouse_report_t *boot = (const hid_mouse_report_t *) report;

  //------------- button state (byte 0 in both boot and standard layouts) ----//
  uint8_t buttons = report[0];
  _keyboard_host_state.buttons |=
      (buttons & MOUSE_BUTTON_LEFT   ?   mouseLeftMapping : _keyboard_host_state.buttons)
    | (buttons & MOUSE_BUTTON_MIDDLE ? mouseMiddleMapping : _keyboard_host_state.buttons)
    | (buttons & MOUSE_BUTTON_RIGHT  ?  mouseRightMapping : _keyboard_host_state.buttons)
  ;

  //------------- cursor movement -------------//
  int32_t dx, dy, dz;
  bool useParsed = _mouse_report_parsed &&
                   (_mouse_report_id == 0 || report[0] == _mouse_report_id);
  if (useParsed) {
    dx = extract_mouse_field(report, len, _mouse_x_offset, _mouse_x_size, _mouse_x_signed);
    dy = extract_mouse_field(report, len, _mouse_y_offset, _mouse_y_size, _mouse_y_signed);
    dz = _mouse_wheel_size ? extract_mouse_field(report, len, _mouse_wheel_offset, _mouse_wheel_size, true) : 0;
  } else {
    dx = boot->x; dy = boot->y; dz = boot->wheel;
  }
  // Clamp to int8 so the existing sensitivity scaling stays valid for 16-bit mice.
  int8_t cx = dx > 127 ? 127 : (dx < -127 ? -127 : (int8_t)dx);
  int8_t cy = dy > 127 ? 127 : (dy < -127 ? -127 : (int8_t)dy);

  mouseX = cx;
  mouseY = cy;
  mouseZ = dz;
  mouseActive = true;

  if (mouseMovementMode == MOUSE_MOVEMENT_NONE) {
    return;
  }

  // Collect raw motion for this frame; process() turns it into a smoothed
  // velocity -> stick deflection (direct mouse feel, no accumulation/momentum).
  mousePendingX += (float)cx;
  mousePendingY += (float)cy;
}
