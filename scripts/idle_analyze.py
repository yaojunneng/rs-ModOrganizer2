import glob, re, statistics, os
base = r'E:\Modding\projects\mo2-rust-rebuild'
res = {'0': [], '1': []}
for f in sorted(glob.glob(base + r'\idle_*.log')):
    mode = os.path.basename(f).split('_')[1]
    txt = open(f, encoding='utf-8', errors='replace').read()
    times = [float(m) for m in re.findall(r'DirectoryRefresher::refresh\(\) ([0-9.]+) ms', txt)]
    rust = re.findall(r'rust refresher: 185408 files from 519 origins in ([0-9.]+) ms \(scan ([0-9.]+) ms, tree ([0-9.]+) ms', txt)
    # last refresh = idle hook triggered one (2nd refresh)
    if len(times) >= 2:
        res[mode].append((times[-1], rust[-1] if rust else None))
    print(os.path.basename(f), 'refreshes=', times, 'rust=', rust[-1] if rust else None)
for mode in ('0','1'):
    vals = [x[0] for x in res[mode]]
    if vals: print('mode', mode, 'idle refresh median=%.1f ms' % statistics.median(vals), 'vals=', vals)
