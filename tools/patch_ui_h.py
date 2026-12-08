from pathlib import Path
p = Path(__file__).resolve().parent.parent / "src" / "ui.h"
text = p.read_text(encoding="utf-8")
old_screen = "enum Screen { SCR_MAIN, SCR_WATCH, SCR_LOCK, SCR_PIN, SCR_LIST, SCR_SETTINGS, SCR_WIFI, SCR_VOLUME };"
new_screen = "enum Screen { SCR_MAIN, SCR_WATCH, SCR_LOCK, SCR_PIN, SCR_PATTERN, SCR_LOCK_ANIME, SCR_LIST, SCR_SETTINGS, SCR_WIFI, SCR_VOLUME };"
old_act = """enum UiAction {
  A_NEXT_BOT, A_PREV_BOT, A_REPLAY, A_SETTINGS, A_RECENT, A_UNREAD, A_BACK,
  A_WATCH_TAP, A_SETTING_ITEM, A_USE_PIN, A_PIN_SUBMIT, A_PIN_CANCEL, A_WIFI_CANCEL, A_LIST_ITEM,
  A_VOLUME, A_VOL_UP, A_VOL_DOWN,
};"""
new_act = """enum UiAction {
  A_NEXT_BOT, A_PREV_BOT, A_REPLAY, A_SETTINGS, A_RECENT, A_UNREAD, A_BACK,
  A_WATCH_TAP, A_SETTING_ITEM, A_USE_PIN, A_PIN_SUBMIT, A_PIN_CANCEL, A_WIFI_CANCEL, A_LIST_ITEM,
  A_VOLUME, A_VOL_UP, A_VOL_DOWN,
  A_QUICK_LOCK, A_USE_PATTERN, A_USE_VOICE, A_PATTERN_SUBMIT, A_PATTERN_CANCEL,
  A_LOCK_ANIME_DONE, A_PATTERN_ENROLL_DONE,
};"""
assert old_screen in text, "screen enum missing"
assert old_act in text, "action enum missing"
text = text.replace(old_screen, new_screen).replace(old_act, new_act)
# declarations
needle = "void uiShowLock(bool pinEnabled);\nvoid uiShowPin();"
repl = """void uiShowLock(bool pinEnabled);
void uiShowPin();
void uiShowPattern(bool enroll);           // enroll=true: draw twice to set
void uiShowLockAnime();                    // ~0.7s padlock flourish then A_LOCK_ANIME_DONE
bool uiPatternConfiguredHint(bool on);     // show/hide Pattern entry on lock face
void uiSetPatternStatus(const char *s);
void uiPatternShakeWrong();
void uiPatternClearTrail();"""
assert needle in text
text = text.replace(needle, repl)
if "void uiPinClear();" in text and "uiPatternClearTrail" not in text.split("void uiPinClear();")[0]:
    pass
p.write_text(text, encoding="utf-8")
print("ui.h patched OK")
