// Direct mouse & touchscreen interaction with the game's native UIKit menus and battle UIs.
#pragma once
#include <stdbool.h>

void mouse_ui_configure(void);
void mouse_ui_on_pointer_move(float px, float py);   // drawable pixels
void mouse_ui_on_pointer_click(float px, float py);  // drawable pixels
void mouse_ui_notify_wheel(void);                    // briefly suppresses micro-hover jitter while scrolling
bool mouse_ui_poll_unconsumed_click(void);           // true once if a queued UI click missed all widgets (fallback to BTN_A)
bool mouse_ui_is_active(void);                       // true while an active UIKit page has selectable widgets
bool mouse_ui_is_hovering_widget(void);              // true while pointer is over a selectable UIKit widget
