p='src/main.cpp'
s=open(p,encoding='utf-8',errors='surrogateescape').read()
probe='''static void netGateProbe() {
  // Nudge a verification round trip so the icon can go green soon (respects join backoff).
  if (wifiUp() && !pollQueued && !portalActive()) { pollQueued = true; enqueue(J_POLL); }
}
'''
assert s.count(probe)==1
s=s.replace(probe,'static void netGateProbe();  // meeting15: defined after enqueue()\n')
anchor='static bool enqueue(JobType t, uint8_t *data = nullptr, size_t len = 0, const char *arg = "", int id = 0) {'
i=s.index(anchor)
# find end of enqueue function: first "\n}\n" after anchor
j=s.index('\n}\n',i)+3
s=s[:j]+'\n// meeting15\n'+probe+s[j:]
open(p,'w',encoding='utf-8',errors='surrogateescape',newline='').write(s)
print('moved')
