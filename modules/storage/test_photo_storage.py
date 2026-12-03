import contextlib, importlib.util, io, json, os, stat, subprocess, sys, unittest, tempfile
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
spec=importlib.util.spec_from_file_location('storage',Path(__file__).with_name('photo_storage.py'));s=importlib.util.module_from_spec(spec);spec.loader.exec_module(s)
class StorageTests(unittest.TestCase):
    def test_reserved_capacity(self):
        with self.assertRaises(RuntimeError):s.assert_capacity(s.SIZE+s.RESERVE-1)
        s.assert_capacity(s.SIZE+s.RESERVE)
    def test_photo_capacity_keeps_capture_reservation(self):
        with tempfile.TemporaryDirectory() as d:
            image=Path(d)/'internal-photos.img'
            with patch.object(s,'IMAGE',image):
                self.assertEqual(s.image_capacity(20*s.GIB),13*s.GIB)
                spool=image.parent/'capture-work.ext4'
                spool.touch()
                spool.chmod(0o600)
                with spool.open('r+b') as stream:
                    stream.truncate(s.CAPTURE_RESERVE)
                self.assertEqual(s.image_capacity(20*s.GIB),13*s.GIB)
    def test_sd_never_internal(self):
        for path in ('/dev/mmcblk0p8','/dev/sda','/dev/mmcblk1p0','/dev/mmcblk1p1/../../mmcblk0'):
            with self.assertRaises(RuntimeError):s.validate_sd(path,'vfat','/dev/mmcblk1')
        s.validate_sd('/dev/mmcblk1p1','vfat','/dev/mmcblk1')
    def test_no_unrecognized_format(self):
        with self.assertRaises(RuntimeError):s.validate_sd('/dev/mmcblk1p1','crypto_LUKS','/dev/mmcblk1')
    def test_fuse_mount_must_still_identify_as_exfat_on_sd(self):
        with patch.object(s,'run',return_value='exfat') as run:
            self.assertEqual(s.validate_sd('/dev/mmcblk1p1','fuseblk','/dev/mmcblk1'),'exfat')
            run.assert_called_once_with('blkid','-p','-s','TYPE','-o','value','/dev/mmcblk1p1')
        with patch.object(s,'run',return_value='ext4'):
            with self.assertRaisesRegex(RuntimeError,'FUSE'):
                s.validate_sd('/dev/mmcblk1p1','fuseblk','/dev/mmcblk1')
    def test_sd_card_swap_does_not_inherit_old_capacity(self):
        disk='/dev/mmcblk1'
        mounted={'source':disk+'p1','fstype':'vfat'}
        with patch.object(s,'read',return_value='{}'),patch.object(s,'run',return_value='exfat'):
            with self.assertRaisesRegex(RuntimeError,'原挂载为 vfat，当前为 exfat'):
                s.sd_mount_format(mounted,disk,[disk,'21','b'])
        state='{"source":"/dev/mmcblk1p1","filesystem":"vfat","identity":["/dev/mmcblk1","20","a"]}'
        with patch.object(s,'read',return_value=state),patch.object(s,'run') as run:
            with self.assertRaisesRegex(RuntimeError,'已更换'):
                s.sd_mount_format(mounted,disk,[disk,'21','b'])
            run.assert_not_called()
    def test_internal_auto_repair_only_known_dirty_flag(self):
        scan = ("fsck.fat 4.2 (2021-01-31)\n"
                "There are differences between boot sector and its backup.\n"
                "This is mostly harmless. Differences: (offset:original/backup)\n"
                "  65:01/00\n  Not automatically fixing this.\n"
                "Dirty bit is set. Fs was not properly unmounted and some data may be corrupt.\n"
                " Automatically removing dirty bit.\n\nLeaving filesystem unchanged.\n"
                "/photo.img: 153 files, 31331/3177718 clusters\n")
        dirty = subprocess.CalledProcessError(1,'fsck.vfat',output=scan,stderr='')
        with (patch.object(s,'run',side_effect=[dirty,'','repaired','clean']) as run,
              patch.object(s,'exported',return_value=False),
              patch.object(s,'STATE',Path('/nonexistent'))):
            s.check_internal_fat()
            self.assertEqual([call.args[:2] for call in run.call_args_list],
                             [('fsck.vfat','-n'),('losetup','-j'),('fsck.vfat','-a'),('fsck.vfat','-n')])
        damaged = subprocess.CalledProcessError(1,'fsck.vfat',output=scan+'Missing clusters\n',stderr='')
        with patch.object(s,'run',side_effect=damaged) as run:
            with self.assertRaisesRegex(RuntimeError,'Missing clusters'):
                s.check_internal_fat()
            self.assertEqual(run.call_count,1)
    def test_live_writers_block_export(self):
        with patch.object(s,'exported',return_value=False),patch.object(s,'safe_image'),patch.object(s,'writers_running',return_value=['12']),patch.object(s,'write') as write:
            with self.assertRaisesRegex(RuntimeError,'仍在写入'):s.begin_export()
            write.assert_not_called()
    def test_missing_host_blocks_export(self):
        with patch.object(s,'exported',return_value=False),patch.object(s,'safe_image'),patch.object(s,'writers_running',return_value=[]),patch.object(s,'host_connected',return_value=False),patch.object(s,'write') as write:
            with self.assertRaisesRegex(RuntimeError,'电脑'):s.begin_export()
            write.assert_not_called()
    def test_missing_mount_no_fallback(self):
        with patch.object(s,'mounted',return_value=None):self.assertFalse(s.volume(Path('/mnt/no'))['ready'])
    def test_mounted_export_blocked(self):
        with patch.object(s,'safe_image'),patch.object(s,'exported',return_value=True):
            with self.assertRaisesRegex(RuntimeError,'再挂载机内卷'):s.mount_internal()
    def test_local_retry_recovers_interrupted_export(self):
        with (patch.object(s,'STATE',SimpleNamespace(exists=lambda:True)),
              patch.object(s,'exported',return_value=False),
              patch.object(s,'end_export') as end,patch.object(s,'mount_internal') as mount):
            s.retry_internal_mount()
            end.assert_called_once()
            mount.assert_not_called()
    def test_ejected_lun_keeps_the_export_transaction_visible(self):
        with (patch.object(s,'STATE',SimpleNamespace(exists=lambda:True)),
              patch.object(s,'exported',return_value=False)):
            self.assertTrue(s.export_pending())
    def test_readonly_recovery_checks_loop_identity(self):
        volume={'source':'/dev/loop1','options':'ro,nodev'}
        with (patch.object(s,'STATE',SimpleNamespace(exists=lambda:False)),
              patch.object(s,'mounted',return_value=volume),
              patch.object(s,'writers_running',return_value=[]),
              patch.object(s,'safe_image'),
              patch.object(s,'exported',return_value=False),
              patch.object(s,'run',side_effect=['/other.img']) as run,
              patch.object(s,'mount_internal') as mount):
            with self.assertRaisesRegex(RuntimeError,'安全'):s.retry_internal_mount()
            self.assertEqual(run.call_count,1)
            mount.assert_not_called()

class ExportOrderTests(unittest.TestCase):
    def test_unmount_before_lun_and_readonly_before_bind(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            root=Path(d);g=root/'g';cfg=g/'configs/b.1';cfg.mkdir(parents=True);fn=g/'functions/mass_storage.phaseone';fn.parent.mkdir();(g/'functions/ffs.adb').mkdir();(cfg/'adb').symlink_to(g/'functions/ffs.adb')
            events=[];mountcalls=iter([{'source':'loop'},None]);
            def wr(p,v):events.append((str(p),str(v)))
            with patch.multiple(s,GADGET=g,CONFIG=cfg,FUNCTION=fn,LINK=cfg/'phaseone-photos'),patch.object(s,'exported',return_value=False),patch.object(s,'safe_image'),patch.object(s,'writers_running',return_value=[]),patch.object(s,'host_connected',return_value=True),patch.object(s,'read',side_effect=lambda p,*a:'1' if str(p).endswith('/ro') else 'usb0'),patch.object(s,'save_state'),patch.object(s,'mounted',side_effect=lambda p:next(mountcalls)),patch.object(s,'run',side_effect=lambda *a,**kwargs:events.append(tuple(map(str,a)))),patch.object(s,'write',side_effect=wr):
                s.begin_export()
            unmount=next(i for i,e in enumerate(events) if e[0]=='umount');file=next(i for i,e in enumerate(events) if e[0].endswith('/file'));ro=next(i for i,e in enumerate(events) if e[0].endswith('/ro'));bind=max(i for i,e in enumerate(events) if e[0].endswith('/UDC'));self.assertLess(unmount,file);self.assertLess(ro,file);self.assertLess(file,bind);self.assertEqual(events[ro][1],'1')

    def test_end_export_restores_relative_configfs_target_when_already_unbound(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            gadget = root / 'config/usb_gadget/rockchip'
            config = gadget / 'configs/b.1'
            adb = gadget / 'functions/ffs.adb'
            mass_storage = gadget / 'functions/mass_storage.phaseone'
            config.mkdir(parents=True)
            adb.mkdir(parents=True)
            (mass_storage / 'lun.0').mkdir(parents=True)
            (gadget / 'UDC').touch()
            export_link = config / 'phaseone-photos'
            export_link.symlink_to(mass_storage)
            state = root / 'export-state.json'
            state.write_text(json.dumps({
                'phase': 'exported',
                'links': {'f-ffs.adb': '../../../../usb_gadget/rockchip/functions/ffs.adb'},
            }))
            image = root / 'photos.img'
            image.touch()
            with (patch.multiple(s, GADGET=gadget, CONFIG=config, FUNCTION=mass_storage,
                                 LINK=export_link, STATE=state, IMAGE=image),
                  patch.object(s, 'write', wraps=s.write) as write,
                  patch.object(s, 'mount_internal') as mount):
                s.end_export()
            write.assert_called_once_with(mass_storage / 'lun.0/file', '')
            self.assertEqual((config / 'f-ffs.adb').readlink(), adb)
            self.assertFalse(export_link.is_symlink())
            self.assertFalse(state.exists())
            mount.assert_called_once()


class SettingsStorageTests(unittest.TestCase):
    @contextlib.contextmanager
    def local_volume(self, path):
        fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
        try:
            yield path, fd
        finally:
            os.close(fd)

    def test_sd_format_rejects_alias_mount_and_active_writer(self):
        disk = '/dev/mmcblk8'
        target = disk + 'p1'
        identity = (disk, 'a' * 32, target, '179:9', '179:8')
        root_alias = {'target': '/boot', 'source': '/dev/by-uuid/abc', 'maj:min': '179:9'}
        with (patch.object(s, 'writers_running', return_value=[]),
              patch.object(s, 'exported', return_value=False),
              patch.object(s, 'STATE', Path('/nonexistent')),
              patch.object(s.shutil, 'which', return_value='/usr/sbin/mkfs.vfat'),
              patch.object(s, 'sd_format_target', return_value=identity),
              patch.object(s, 'mounts', return_value=[root_alias]),
              patch.object(s, 'run') as run):
            with self.assertRaisesRegex(RuntimeError, '其他位置'):
                s.format_sd()
            run.assert_not_called()
            with patch.object(s, 'writers_running', return_value=['142']):
                with self.assertRaisesRegex(RuntimeError, '停止拍摄'):
                    s.format_sd()
            run.assert_not_called()

    def test_volume_format_requires_system_mount_inventory(self):
        error = subprocess.CalledProcessError(1, 'findmnt')
        with patch.object(s, 'run', side_effect=error):
            with self.assertRaisesRegex(RuntimeError, '停止格式化'):
                s.mounts(strict=True)

    def test_sd_format_pins_device_and_remounts(self):
        disk = '/dev/mmcblk8'
        target = disk + 'p1'
        identity = (disk, 'a' * 32, target, '179:9', '179:8')
        local_mount = {'target': str(s.SD), 'source': target, 'maj:min': '179:9'}
        events = []
        with (patch.object(s, 'writers_running', return_value=[]),
              patch.object(s, 'exported', return_value=False),
              patch.object(s, 'STATE', Path('/nonexistent')),
              patch.object(s.shutil, 'which', return_value='/usr/sbin/mkfs.vfat'),
              patch.object(s, 'sd_format_target', return_value=identity),
              patch.object(s, 'mounts', side_effect=[[local_mount], []]),
              patch.object(s, 'device_number', return_value='179:9'),
              patch.object(s.os, 'open', return_value=111),
              patch.object(s.os, 'fstat', return_value=SimpleNamespace(st_mode=stat.S_IFBLK, st_rdev=13)),
              patch.object(s.os, 'close', side_effect=lambda fd: events.append(('close', fd))),
              patch.object(s, 'run', side_effect=lambda *a, **k: events.append((a[0], a[1:], k))),
              patch.object(s, 'mount_sd', side_effect=lambda: events.append(('mount',)))):
            s.format_sd()
        self.assertEqual([e[0] for e in events], ['sync', 'umount', 'mkfs.vfat', 'close', 'mount'])
        self.assertEqual(events[2][1][-1], '/proc/self/fd/111')
        self.assertEqual(events[2][2]['pass_fds'], (111,))

    def test_sd_rejects_new_card_before_opening_format_device(self):
        disk = '/dev/mmcblk8'
        identity = (disk, 'a' * 32, disk + 'p1', '179:9', '179:8')
        replacement = (disk, 'b' * 32, *identity[2:])
        with (patch.object(s, 'writers_running', return_value=[]),
              patch.object(s, 'exported', return_value=False),
              patch.object(s, 'STATE', Path('/nonexistent')),
              patch.object(s.shutil, 'which', return_value='/usr/sbin/mkfs.vfat'),
              patch.object(s, 'sd_format_target', side_effect=[identity, replacement]),
              patch.object(s, 'mounts', return_value=[]),
              patch.object(s, 'run') as run):
            with self.assertRaisesRegex(RuntimeError, '替换'):
                s.format_sd()
            run.assert_not_called()

    def test_log_artifacts_are_unique_and_failure_is_not_published(self):
        with tempfile.TemporaryDirectory() as root:
            volume = Path(root)
            with (patch.object(s, 'open_volume', side_effect=lambda *a, **k: self.local_volume(volume)),
                  patch.object(s, 'write_journal', side_effect=lambda out, _: out.write(b'Boot log\n'))):
                first = s.export_logs('internal')
                second = s.export_logs('internal')
            self.assertNotEqual(first['log_path'], second['log_path'])
            self.assertEqual(Path(first['log_path']).read_bytes(), b'Boot log\n')
            self.assertEqual(first['log_size_bytes'], 9)
            with (patch.object(s, 'open_volume', side_effect=lambda *a, **k: self.local_volume(volume)),
                  patch.object(s, 'write_journal', side_effect=RuntimeError('failed'))):
                with self.assertRaisesRegex(RuntimeError, 'failed'):
                    s.export_logs('internal')
            self.assertEqual(len(list(volume.iterdir())), 2)

    def test_journal_stream_is_bounded(self):
        popen = subprocess.Popen
        with patch.object(s.subprocess, 'Popen', side_effect=lambda _args, **kwargs:
                          popen([sys.executable, '-c', 'import sys; sys.stdout.write("x" * 4096)'], **kwargs)):
            output = io.BytesIO()
            s.write_journal(output, 256)
        self.assertEqual(len(output.getvalue()), 256)
        self.assertIn('达到导出大小上限', output.getvalue().decode())

    def test_update_pack_list_accepts_regular_archives_at_root_and_updates(self):
        with tempfile.TemporaryDirectory() as root:
            volume = Path(root)
            updates = volume / 'updates'
            updates.mkdir()
            (volume / 'B.bin').write_bytes(b'stub')
            (updates / 'a.bin').write_bytes(b'stub')
            (updates / 'fake.bin').symlink_to(volume / 'B.bin')
            (volume / 'empty.bin').touch()
            (volume / 'not-an-update.txt').write_bytes(b'stub')
            with (patch.object(s, 'sd_device', return_value='/dev/mmcblk8'),
                  patch.object(s, 'open_volume', side_effect=lambda _: self.local_volume(volume))):
                result = s.update_packages()
            self.assertEqual([item['name'] for item in result['packages']], ['a.bin', 'B.bin'])
            self.assertEqual(result['packages'][0]['path'], str(updates / 'a.bin'))
            self.assertFalse(result['scan_limited'])

    def test_update_cards_sort_by_embedded_build_time(self):
        with tempfile.TemporaryDirectory() as root:
            volume = Path(root)
            for name, time in [('v10.bin', '2026-11-28T13:00:00Z'), ('v2.bin', '2026-11-29T11:00:00Z')]:
                (volume / name).write_text(time)
            (volume / 'previous-format.bin').write_text('legacy')
            (volume / 'broken.bin').write_text('bad')
            def metadata(source):
                value = source.read().decode()
                if value == 'bad':
                    raise ValueError('bad header')
                return {'built_at': value} if value != 'legacy' else {}
            with (patch.object(s, 'sd_device', return_value='/dev/mmcblk8'),
                  patch.object(s, 'open_volume', side_effect=lambda _: self.local_volume(volume))):
                packages = s.update_packages(metadata)['packages']
            self.assertEqual([item['name'] for item in packages], ['v2.bin', 'v10.bin', 'broken.bin', 'previous-format.bin'])
            self.assertEqual([item['name'] for item in packages if item.get('latest')], ['v2.bin'])
            self.assertTrue(packages[2]['invalid_header'])


if __name__=='__main__':unittest.main()
