#pragma once

#define IDI_APP_ICON        101

// Tray menu commands
#define IDM_TRAY_CAPTURE    1001
#define IDM_TRAY_CLOSE_PINS 1002
#define IDM_TRAY_HOTKEY     1003
#define IDM_TRAY_AUTOSTART  1004
#define IDM_TRAY_ABOUT      1005
#define IDM_TRAY_EXIT       1006

// Pin window context menu commands
#define IDM_PIN_COPY        2001
#define IDM_PIN_SAVE        2002
#define IDM_PIN_RESET_ZOOM  2003
#define IDM_PIN_ALPHA_100   2004
#define IDM_PIN_ALPHA_85    2005
#define IDM_PIN_ALPHA_70    2006
#define IDM_PIN_ALPHA_50    2007
#define IDM_PIN_CLOSE       2008
#define IDM_PIN_CLOSE_ALL   2009

// Custom window messages
#define WM_TRAYICON         (WM_APP + 1)
#define WM_TRIGGER_CAPTURE  (WM_APP + 2)
#define WM_CAPTURE_DONE     (WM_APP + 3)
#define WM_CAPTURE_PIN      (WM_APP + 4)
#define WM_PIN_CLOSED       (WM_APP + 5)

// Hotkey IDs
#define HOTKEY_CAPTURE      1
