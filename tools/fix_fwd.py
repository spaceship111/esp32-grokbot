from pathlib import Path
p = Path(__file__).resolve().parent.parent / "src" / "main.cpp"
t = p.read_text(encoding="utf-8")
needle = "static bool patternConfigured = false;"
fwd = 'static void showNotice(const char *msg, uint32_t ms, Turn next, const char *reason, Mood m = MOOD_ERROR);\n\n'
pre, _, _ = t.partition(needle)
if "static void showNotice(const char *msg, uint32_t ms, Turn next" in pre:
    print("fwd already present")
else:
    if needle not in t:
        raise SystemExit("needle missing")
    t = t.replace(needle, fwd + needle, 1)
    p.write_text(t, encoding="utf-8")
    print("fwd added")
u = Path(__file__).resolve().parent.parent / "src" / "ui.cpp"
ut = u.read_text(encoding="utf-8")
ut2 = ut.replace(
    "static lv_obj_t *patDots[9], *patLineLayer, *lblPatTitle, *lblPatStatus;",
    "static lv_obj_t *patDots[9], *lblPatTitle, *lblPatStatus;",
)
if ut2 != ut:
    u.write_text(ut2, encoding="utf-8")
    print("ui unused fixed")
else:
    print("ui already clean or pattern missing")
