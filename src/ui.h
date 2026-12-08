#pragma once
#include <Arduino.h>
#include <vector>

enum Mood { MOOD_IDLE, MOOD_LISTEN, MOOD_THINK, MOOD_WORK, MOOD_SPEAK, MOOD_HAPPY, MOOD_ERROR, MOOD_LOCKED, MOOD_SLEEPY, MOOD_MEETING };
enum Screen { SCR_MAIN, SCR_WATCH, SCR_LOCK, SCR_PIN, SCR_PATTERN, SCR_LOCK_ANIME, SCR_LIST, SCR_SETTINGS, SCR_WIFI, SCR_VOLUME, SCR_CHOICE };
enum UiAction {
  A_NEXT_BOT, A_PREV_BOT, A_REPLAY, A_SETTINGS, A_RECENT, A_UNREAD, A_BACK,
  A_WATCH_TAP, A_SETTING_ITEM, A_USE_PIN, A_PIN_SUBMIT, A_PIN_CANCEL, A_WIFI_CANCEL, A_LIST_ITEM,
  A_VOLUME, A_VOL_UP, A_VOL_DOWN,
  A_QUICK_LOCK, A_USE_PATTERN, A_USE_VOICE, A_PATTERN_SUBMIT, A_PATTERN_CANCEL,
  A_LOCK_ANIME_DONE, A_PATTERN_ENROLL_DONE, A_PIN_ENROLL_DONE,
  A_VOICE_CANCEL,  // lock5: cancel on the "Set passphrase" screen
  A_MEETING_ENTER, // meeting3: Settings / select Meeting bot -> standby
  A_MEETING_EXIT,  // meeting5: swipe away from Meeting bot (no Exit pill)
  A_CHOICE,        // meeting7: big-button choice; idx=option, arg=choiceId
};
typedef void (*UiActionCb)(UiAction a, int idx, const char *arg);

void uiInit(UiActionCb cb);
void uiLoop();
void uiPointerEnable(bool en);  // false = ignore touch for LVGL (PTT hold)

Screen uiScreen();
void uiShowMain();
void uiShowWatch();
void uiShowLock(bool pinEnabled);
void uiShowPin(bool enroll = false);     // enroll=true: enter 4-8 digits twice -> A_PIN_ENROLL_DONE
void uiSetPinAvailable(bool on);         // lock4: show/hide PIN buttons (hidden when no PIN set)
void uiSetVoiceAvailable(bool on);       // lock5b: show/hide "Hold BOOT: say passphrase" on the pattern screen
void uiShowVoiceEnroll(const char *title, const char *hint);  // lock5: SCR_LOCK laid out for setting the passphrase
void uiShowPattern(bool enroll);           // enroll=true: draw twice to set
void uiShowLockAnime();                    // ~0.7s padlock flourish then A_LOCK_ANIME_DONE
bool uiPatternConfiguredHint(bool on);     // show/hide Pattern entry on lock face
void uiSetPatternStatus(const char *s);
void uiPatternShakeWrong();
void uiPatternClearTrail();
void uiShowWifi(const String &ap, const String &pass);
void uiShowList(const char *title, const std::vector<String> &items);
void uiShowSettings(const std::vector<String> &items);
void uiSetSettingsTitle(const char *title);
void uiSetLinkStatus(bool online);  // top-center: green Wi-Fi if online, amber warning if offline
// meeting12: tri-state link icon. LINK_CONNECTING = grey Wi-Fi (associating, or associated but no
// HTTPS round trip verified yet); LINK_ONLINE = green (verified); LINK_OFFLINE = amber warning.
enum LinkState { LINK_OFFLINE = 0, LINK_CONNECTING = 1, LINK_ONLINE = 2, LINK_BT = 3 };  // meeting18: LINK_BT = Bluetooth mode
void uiSetLinkState(LinkState st);

void uiSetBot(int idx);
void uiSetMood(Mood m);
void uiSetStatus(const char *s);
void uiSetCaption(const String &s);
void uiSetUnread(int n);
void uiSetBattery(int soc, bool charging);
void uiSetLockStatus(const char *s);
void uiSetWifiStatus(const char *s);
void uiSetMicLevel(int lvl);
void uiPinClear();
void uiSetPinStatus(const char *s);  // message on the PIN pad (clears entry)

// Wake: ~1s fullscreen clock, then settle under battery percent.
void uiStartClockWelcome();
void uiShowVolume(int percent);  // on-screen level toast
void uiShowVolumeScreen(int percent);  // big +/- volume page
void uiSetBusy(const char *base);  // animated "Thinking..." status; nullptr stops
void uiSetMeetingMode(bool on);  // meeting6: meeting chrome flag (no Exit pill)
// meeting7: reusable big-button question (prompt + up to 4 options). Fires A_CHOICE.
void uiShowChoice(const char *prompt, const char *const *options, int nOptions, const char *choiceId);
void uiNotifySpeakEnded();
bool uiTakeCreditsDone();  // true once after reply credits+3s+TTS finished (or caption cleared)
void uiFlush();  // pump LVGL once so status paints before blocking work         // TTS finished — idle only after credits scroll ends
