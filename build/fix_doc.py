import io

p = r'D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\docs\海滩万人60帧方案.md'
s = io.open(p, encoding='utf-8').read()

old_deliver = '- 交付：`reVC-HunterTest.exe` md5 `0fe1096cd01c7ee45ccf198d4113b0e0`（历史：、`74496a5cb4da75cf80b71507e99872f8`、`ec2806e71a6c29e8ff49bb4c6ce830e7`）；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）'
new_deliver = '- 交付：`reVC-HunterTest.exe` md5 `3aac91912a251d6bfa152cbd86f98f70`（历史：`0fe1096cd01c7ee45ccf198d4113b0e0`、`74496a5cb4da75cf80b71507e99872f8`、`ec2806e71a6c29e8ff49bb4c6ce830e7`）；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）'
assert old_deliver in s
s = s.replace(old_deliver, new_deliver)

old_row_tail = '消除圆形色块；交付 md5 `0fe1096cd01c7ee45ccf198d4113b0e0` |'
new_row_tail = '消除圆形色块；反射捕获移到 `RenderEffects` 之后（含路灯点光与 corona，水面取上一帧），交付 md5 `3aac91912a251d6bfa152cbd86f98f70` |'
assert old_row_tail in s
s = s.replace(old_row_tail, new_row_tail)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('doc updated')
