# meeting17 patch: meeting16 main.cpp -> meeting17 (Meeting-bot start-state sync + BLE phase 1 hooks).
import hashlib, re, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parent
src = ROOT / "src" / "main.cpp"
bak = ROOT / "src" / "main.cpp.bak-meeting16"
raw = bak.read_bytes()
assert hashlib.md5(raw).hexdigest() == "8979cdd194c25ae25bb07ec5e9549dba", "backup is not meeting16 main.cpp"
crlf = b"\r\n" in raw
t = raw.decode("utf-8").replace("\r\n", "\n")

def rep(old, new, count=1):
    global t
    n = t.count(old)
    if n != count:
        sys.exit(f"PATCH FAIL ({n} hits, want {count}): {old[:70]!r}")
    t = t.replace(old, new)

rep('#include "bots.h"\n', '#include "bots.h"\n#include "ble_link.h"  // meeting17: BLE phase 1 (advertise + stub GATT)\n')

SYNC = '''
// meeting17: make the meeting UI state match the selected bot. Boot, wake and unlock call this so a badge
// that is already on the Meeting bot shows "BOOT = start" (and BOOT starts a meeting) without a bot swap.
// Lock (doLocalLock / applyLockPolicy) clears meetingMode; nothing restored it before meeting17.
// Same state the bot-swap path reaches via meetingEnterMode(), minus its beep / reset of a live take.
static void meetingSyncToBot(const char *why) {
  if (lockActive() || !isMeetingBotSelected()) return;
  meetingMode = true;
  uiSetMeetingMode(true);
  if (uiScreen() == SCR_MAIN && turn == T_IDLE) setTurn(T_IDLE, why);  // renderTurn -> meeting standby
  Serial.printf("meeting mode SYNC (%s) live=%d\\n", why, (int)meetingUiLive());
}
'''
rep('  Serial.println("meeting mode EXIT");\n}\n', '  Serial.println("meeting mode EXIT");\n}\n' + SYNC)

rep('  showNotice("Unlocked", 1500, T_IDLE, reason, MOOD_HAPPY);\n  beep(784, 80);\n',
    '  showNotice("Unlocked", 1500, T_IDLE, reason, MOOD_HAPPY);\n  beep(784, 80);\n  meetingSyncToBot("unlock");  // meeting17\n')

rep('''          if (turn == T_IDLE) showNotice("Lock off: no passphrase set", 2500, T_IDLE, "lock off", MOOD_IDLE);
        }
''', '''          if (turn == T_IDLE) showNotice("Lock off: no passphrase set", 2500, T_IDLE, "lock off", MOOD_IDLE);
        }
        meetingSyncToBot("lock off");  // meeting17
''')

# sleep: BLE fully off before light sleep (no BT modem sleep in core 2.0.17), back on after wake
rep('''  wifiOff();
  Serial.flush();
  gpio_wakeup_enable''', '''  wifiOff();
  bleSuspend();  // meeting17
  Serial.flush();
  gpio_wakeup_enable''')
rep('''  pollQueued = true;
  enqueue(J_POLL);
}
''', '''  pollQueued = true;
  enqueue(J_POLL);
  meetingSyncToBot("wake");  // meeting17
  bleResume();               // meeting17: re-init + fast advertising
}
''')

# setup tail
m = re.search(r'(    enqueue\(J_LOCK_STATE\);  // IPv4/TLS ready sooner[^\n]*\n    \}\n)\}\n', t)
if not m:
    sys.exit("PATCH FAIL: setup tail")
t = t[:m.end(1)] + '''  meetingSyncToBot("boot");  // meeting17: after lock policy + home screen
  bleInit(DEVICE_ID, "meeting17");  // meeting17: BLE phase 1; logs "BLE up, heap=.. psram=.."
}
''' + t[m.end():]

rep('  meetingTick();\n  Ev e;\n', '  meetingTick();\n  bleLoop();  // meeting17: heartbeat + adv duty cycle\n  Ev e;\n')

out = t.replace("\n", "\r\n") if crlf else t
src.write_bytes(out.encode("utf-8"))
print("patched main.cpp md5", hashlib.md5(out.encode("utf-8")).hexdigest(), "crlf", crlf)
