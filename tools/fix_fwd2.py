from pathlib import Path
p = Path(__file__).resolve().parent.parent / "src" / "main.cpp"
t = p.read_text(encoding="utf-8")
old = "static void showNotice(const char *msg, uint32_t ms, Turn next, const char *reason, Mood m = MOOD_ERROR) {"
new = "static void showNotice(const char *msg, uint32_t ms, Turn next, const char *reason, Mood m) {"
# only replace the definition (second occurrence / the one with brace)
if t.count(old) < 1:
    raise SystemExit("def not found")
# replace only the definition line with {
idx = t.find(old)
t = t[:idx] + new + t[idx+len(old):]
p.write_text(t, encoding="utf-8")
print("def default removed")
