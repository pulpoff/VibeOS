#!/usr/bin/python3 -I
# make-fixtures.py ROOT: the phone fixture tree under ROOT (tests/fixtures/phone), as the tests read it with LOAD_ROOT:
# a Galaxy S10e's Exynos 9820 (three clusters: four Cortex-A55, two Cortex-A75, two Exynos M4) with its /proc/stat,
# cpuinfo, meminfo, net/dev, diskstats, block devices, a zram swap, mountinfo (a card with a space in its name), an
# etc/passwd of its own and a few processes (init, kthreadd, a kernel thread, a session's apps, a name with a bracket,
# a stopped one). Made up, not read from a phone. (proc/1700, an empty directory, is made by the test: git keeps none.)
import os, sys
root = sys.argv[1]
def w(path, text, binary=False):
    p = os.path.join(root, path)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb' if binary else 'w') as f:
        f.write(text)
# an Exynos 9820's eight cores: four Cortex-A55, two Cortex-A75, two Exynos M4
w('sys/devices/system/cpu/present', '0-7\n')
for pol, cpus, mx, cur in (('policy0', '0 1 2 3', 1950000, 455000), ('policy4', '4 5', 2314000, 1053000),
                           ('policy6', '6 7', 2730000, 2730000)):
    w(f'sys/devices/system/cpu/cpufreq/{pol}/related_cpus', cpus + '\n')
    w(f'sys/devices/system/cpu/cpufreq/{pol}/cpuinfo_max_freq', f'{mx}\n')
    w(f'sys/devices/system/cpu/cpufreq/{pol}/scaling_cur_freq', f'{cur}\n')
info = []
for i in range(8):
    imp, part = ('0x41', '0xd05') if i < 4 else (('0x41', '0xd0a') if i < 6 else ('0x53', '0x003'))
    info.append(f'processor\t: {i}\nBogoMIPS\t: 52.00\nFeatures\t: fp asimd\nCPU implementer\t: {imp}\n'
                f'CPU architecture: 8\nCPU variant\t: 0x1\nCPU part\t: {part}\nCPU revision\t: 0\n')
w('proc/cpuinfo', '\n'.join(info) + '\nHardware\t: Samsung Exynos9820\n')
# /proc/stat: user nice system idle iowait irq softirq steal guest guest_nice
cores = [(1000, 0, 500, 8000, 100, 50, 50), (900, 0, 400, 8300, 50, 25, 25), (800, 0, 300, 8700, 100, 50, 50),
         (700, 0, 300, 8800, 100, 50, 50), (2000, 10, 1000, 6000, 200, 100, 90), (1500, 0, 800, 7300, 200, 100, 100),
         (3000, 0, 1500, 5000, 300, 100, 100), (2500, 0, 1200, 6000, 100, 100, 100)]
tot = [sum(c[i] for c in cores) for i in range(7)]
lines = ['cpu  ' + ' '.join(map(str, tot)) + ' 0 0 0']
for i, c in enumerate(cores):
    lines.append(f'cpu{i} ' + ' '.join(map(str, c)) + ' 0 0 0')
lines += ['intr 1 2 3', 'ctxt 123456', 'btime 1798000000', 'processes 5000', 'procs_running 2', 'procs_blocked 0',
          'softirq 1 2 3']
w('proc/stat', '\n'.join(lines) + '\n')
w('proc/meminfo', '''MemTotal:        5588736 kB
MemFree:          402516 kB
MemAvailable:    2410984 kB
Buffers:           12288 kB
Cached:          1904640 kB
SwapCached:        30208 kB
Active:          2103296 kB
Inactive:        1601536 kB
SwapTotal:       2097148 kB
SwapFree:        1572860 kB
Dirty:               252 kB
Shmem:            101376 kB
''')
w('proc/net/dev', '''Inter-|   Receive                                                |  Transmit
 face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed
    lo:  204800    1000    0    0    0     0          0         0   204800    1000    0    0    0     0       0          0
 wlan0: 734003200  600000    0    0    0     0          0         0 52428800  300000    0    0    0     0       0          0
rmnet_data0: 104857600   90000    0    0    0     0          0         0 10485760   40000    0    0    0     0       0          0
docker0:  999999    10    0    0    0     0          0         0   999999    10    0    0    0     0       0          0
''')
w('proc/diskstats', '''   8       0 sda 40000 100 6000000 50000 20000 300 4000000 60000 0 70000 110000 0 0 0 0
   8       1 sda1 100 0 2000 10 0 0 0 0 0 10 10 0 0 0 0
 179       0 mmcblk0 1000 0 200000 900 10 0 800 10 0 900 910 0 0 0 0
 179       8 mmcblk0boot0 10 0 80 1 0 0 0 0 0 1 1 0 0 0 0
   7       0 loop0 500 0 10000 50 0 0 0 0 0 50 50 0 0 0 0
 254       0 zram0 30000 0 240000 100 40000 0 320000 200 0 300 300 0 0 0 0
 253       0 dm-0 9000 0 900000 50 9000 0 900000 50 0 100 100 0 0 0 0
''')
for d in ('sda', 'mmcblk0', 'mmcblk0boot0', 'loop0', 'zram0', 'dm-0'):
    w(f'sys/block/{d}/dev', '0:0\n')
# zram: orig_data_size compr_data_size mem_used_total ...
w('sys/block/zram0/mm_stat', '536870912 134217728 142606336        0 150000000     1000      100     5000     0\n')
w('proc/self/mountinfo', '''22 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw
23 22 0:5 / /proc rw,nosuid shared:2 - proc proc rw
24 22 0:21 / /sys rw,nosuid shared:3 - sysfs sysfs rw
25 22 0:6 / /dev rw,nosuid shared:4 - devtmpfs udev rw
26 22 0:24 / /run rw,nosuid shared:5 - tmpfs tmpfs rw
27 22 8:1 / /boot rw,relatime shared:6 - vfat /dev/sda1 rw
28 22 179:33 / /media/user/My\\040Card rw,nosuid shared:7 - exfat /dev/mmcblk1p1 rw
29 22 0:40 / /mnt/nas rw shared:8 - nfs4 nas:/export rw
30 24 0:26 / /sys/fs/cgroup rw shared:9 - cgroup2 cgroup2 rw
31 22 0:50 / /tmp rw shared:10 - tmpfs tmpfs rw
''')
w('etc/passwd', 'root:x:0:0:root:/root:/bin/bash\nmessagebus:x:101:101::/nonexistent:/usr/sbin/nologin\n'
                'user:x:1000:1000:User,,,:/home/user:/bin/bash\n')
# processes: pid, comm, state, ppid, utime, stime, priority, nice, threads, start, vsize, uid, cmdline, statm
procs = [
    (1, 'systemd', 'S', 0, 300, 200, 20, 0, 1, 10, 170000000, 0, b'/sbin/init\0splash\0', '42000 3000 2000'),
    (2, 'kthreadd', 'S', 0, 0, 1, 20, 0, 1, 10, 0, 0, b'', '0 0 0'),
    (57, 'kworker/u16:3-events_unbound', 'I', 2, 0, 90, 20, 0, 1, 50, 0, 0, b'', '0 0 0'),
    (640, 'dbus-daemon', 'S', 1, 40, 30, 20, 0, 1, 900, 9000000, 101,
     b'/usr/bin/dbus-daemon\0--system\0--address=systemd:\0', '2300 1100 800'),
    (1200, 'gnome-shell', 'R', 1, 52000, 9000, 20, 0, 24, 2000, 3400000000, 1000,
     b'/usr/bin/gnome-shell\0', '850000 76800 25600'),
    (1300, 'vibeos-clock', 'S', 1, 900, 300, 20, 0, 6, 3000, 900000000, 1000,
     b'/usr/bin/vibeos-clock\0--gapplication-service\0', '120000 15360 9000'),
    (1400, 'Web Content) x', 'S', 1300, 12000, 2000, 25, 5, 30, 4000, 2600000000, 1000,
     b'/usr/lib/firefox-esr/firefox-esr\0-contentproc\0', '600000 51200 20480'),
    (1500, 'pipewire-pulse', 'T', 1, 20, 10, 20, 0, 3, 3500, 100000000, 1000,
     b'/usr/bin/pipewire-pulse\0', '20000 2560 2048'),
    (1600, 'tracker-extract', 'S', 1, 5, 5, 39, 19, 4, 5000, 500000000, 1000,
     b'/usr/libexec/tracker-extract-3\0', '30000 4096 3072'),
]
for pid, comm, st, ppid, ut, sy, pri, nice, thr, start, vsz, uid, cmd, statm in procs:
    f = [ppid, pid, pid, 0, -1, 4194560, 100, 0, 0, 0, ut, sy, 0, 0, pri, nice, thr, 0, start, vsz, 1000]
    w(f'proc/{pid}/stat', f'{pid} ({comm}) {st} ' + ' '.join(map(str, f)) + ' 0' * 30 + '\n')
    w(f'proc/{pid}/status', f'Name:\t{comm[:15]}\nState:\t{st}\nPPid:\t{ppid}\nUid:\t{uid}\t{uid}\t{uid}\t{uid}\n'
                            f'Gid:\t{uid}\t{uid}\t{uid}\t{uid}\nThreads:\t{thr}\n')
    w(f'proc/{pid}/cmdline', cmd, binary=True)
    w(f'proc/{pid}/statm', statm + ' 0 0 0\n')
    w(f'proc/{pid}/wchan', '0' if st == 'R' else 'do_epoll_wait')
    w(f'proc/{pid}/cgroup', f'0::/user.slice/user-{uid}.slice/session-1.scope\n')
# a process directory with no stat (it went while the scan read /proc) and a file that is not a PID
os.makedirs(os.path.join(root, 'proc/1700'), exist_ok=True)
w('proc/version', 'Linux version 6.1\n')
