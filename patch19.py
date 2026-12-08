import io
p='main.cpp'
s=io.open(p,encoding='utf-8',errors='surrogateescape',newline='').read()
def rep(a,b):
    global s
    assert s.count(a)==1, a
    s=s.replace(a,b)
rep('#include <lvgl.h>\n', '''#include <lvgl.h>
#include <esp_attr.h>
#include <esp_system.h>

// meeting19: BT controller RAM. Linking NimBLE pulls the BT controller's .data/.bss into internal
// DRAM, and Arduino 2.0.17 only frees it at boot (esp_bt_controller_mem_release(BTDM) in
// initArduino) when btInUse() is false. Its default (esp32-hal-bt.c, weak) returns true, so
// meeting17/18 kept ~40 KB of internal RAM reserved forever -> TLS ran out (esp-sha, -9984).
// Now: normal boot -> btInUse()=false -> memory released (BLE impossible until reboot).
// Bluetooth mode = software restart with an RTC flag -> btInUse()=true -> BLE available.
#define BT_BOOT_MAGIC 0xB7B0071Eu
RTC_NOINIT_ATTR static uint32_t btBootMagic;
static bool btBootSession = false;
extern "C" bool btInUse() {
  return btBootMagic == BT_BOOT_MAGIC && esp_reset_reason() == ESP_RST_SW;
}
''')
rep('''  bootResetReason = (int)esp_reset_reason();
''','''  bootResetReason = (int)esp_reset_reason();
  btBootSession = btInUse();  // meeting19: decided before setup by initArduino (mem release)
  btBootMagic = 0;            // one-shot: next reset is a normal Wi-Fi boot
  Serial.printf("boot mode: %s\\n", btBootSession ? "BLUETOOTH (BT controller RAM kept)" : "Wi-Fi (BT controller RAM released)");
''')
rep('''static void btModeFinishEnter() {
''','''static void btModeFinishEnter() {
  if (!btBootSession) {
    // meeting19: BT controller RAM was released at boot -> restart straight into Bluetooth mode.
    btHeapLine("BT mode: restarting into Bluetooth boot,");
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    showNotice("Restarting into Bluetooth...", 5000, T_IDLE, "bt reboot", MOOD_WORK);
    lv_timer_handler();
    Serial.flush();
    delay(400);
    btBootMagic = BT_BOOT_MAGIC;
    esp_restart();
    return;
  }
''')
rep('bleInit(DEVICE_ID, "meeting18");','bleInit(DEVICE_ID, "meeting19");')
rep('''  btPhase = BT_OFF;
  // Fresh net state''','''  btPhase = BT_OFF;
  if (btBootSession) {
    // meeting19: BT controller RAM is still reserved in this boot -> clean Wi-Fi boot instead
    // (gets ~40 KB internal heap back for TLS). Lock/settings state is in NVS as before.
    Serial.printf("BT mode OFF -> restart to Wi-Fi mode (%s)\\n", why);
    Serial.flush();
    delay(200);
    btBootMagic = 0;
    esp_restart();
  }
  // Fresh net state''')
rep('''  btHeapLine("boot: Wi-Fi mode (BLE not initialized)");
''','''  Serial.printf("BOOT HEAP after setup: internal free=%u largest=%u min=%u psram=%u (%s boot)\\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), btBootSession ? "Bluetooth" : "Wi-Fi");
  if (btBootSession) {
    // meeting19: user asked for Bluetooth mode before the restart (unlocked then). Queued Wi-Fi
    // jobs are dropped while btMode; btModeTick turns Wi-Fi off and starts NimBLE.
    btMode = true;
    btPhase = BT_ENTER_WAIT;
    btPhaseMs = millis();
    showNotice("Starting Bluetooth...", 30000, T_IDLE, "bt boot", MOOD_WORK);
  }
''')
io.open(p,'w',encoding='utf-8',errors='surrogateescape',newline='').write(s)
print('ok')
