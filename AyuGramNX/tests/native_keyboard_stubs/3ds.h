#pragma once
#include <cstddef>

enum SwkbdType { SWKBD_TYPE_NORMAL, SWKBD_TYPE_NUMPAD };
enum SwkbdButton { SWKBD_BUTTON_NONE, SWKBD_BUTTON_LEFT, SWKBD_BUTTON_MIDDLE, SWKBD_BUTTON_RIGHT };
enum SwkbdResult { SWKBD_NONE = -1, SWKBD_INVALID_INPUT = -2, SWKBD_OUTOFMEM = -3,
                   SWKBD_D2_CLICK2 = 5, SWKBD_HOMEPRESSED = 10 };
enum { SWKBD_ANYTHING, SWKBD_PASSWORD_HIDE };
enum { SWKBD_ALLOW_HOME=1, SWKBD_ALLOW_POWER=2, SWKBD_MULTILINE=4, SWKBD_PREDICTIVE_INPUT=8 };
struct SwkbdState { SwkbdResult result=SWKBD_NONE; int buttons=0; int max_length=0; };
void swkbdInit(SwkbdState*, SwkbdType, int, int);
void swkbdSetInitialText(SwkbdState*, const char*);
void swkbdSetValidation(SwkbdState*, int, int, int);
void swkbdSetFeatures(SwkbdState*, int);
void swkbdSetPasswordMode(SwkbdState*, int);
void swkbdSetHintText(SwkbdState*, const char*);
void swkbdSetButton(SwkbdState*, SwkbdButton, const char*, bool);
SwkbdButton swkbdInputText(SwkbdState*, char*, std::size_t);
SwkbdResult swkbdGetResult(SwkbdState*);

enum APT_HookType { APTHOOK_ONSUSPEND, APTHOOK_ONSLEEP, APTHOOK_ONRESTORE, APTHOOK_ONWAKEUP, APTHOOK_ONEXIT };
