"""Battery voltage, charge state and negotiated input on the R414."""
import json
import hashlib
import stat
import fcntl
import math
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path


TERMINATION_STEP_MA = 40
TERMINATION_CODE = 2  # 80 mA.
ADC_SAMPLE_MASK = 0x30
ADC_AVG = 0x08
ADC_AVERAGING_MASK = ADC_AVG | 0x04  # Include the transient ADC_AVG_INIT bit.
CHARGER_INPUT_MASK = 0x07  # REG1B reports VAC2, VAC1 and VBUS presence.
UNPLUGGED_DISCHARGE_THRESHOLD_MA = -150
CHARGE_PROFILE = Path("/etc/phaseone/bq25792-charge.json")
CHIP_ID = Path("/sys/module/rockchip_cpuinfo/parameters/id")
DEVICE_POWER_CONFIG = Path("/etc/phaseone/device-power.json")
# Legacy paths are never used by normal calibration or charger reads.
VOLTAGE_CALIBRATION = Path("/etc/phaseone/battery-voltage-calibration.json")
SOC_STATE = Path("/run/phaseone-battery-soc.json")
ADC_STATE = Path("/run/phaseone-battery-adc.json")
DISCHARGE_TIME_CONSTANT = 8  # Seconds.
MAX_DISCHARGE_GAP = 15
CAPACITY_MAH = 2400  # Two 3S 1200 mAh packs on the shared battery bus.
MAX_INTEGRATION_GAP = 10  # Never extrapolate a sample across suspend or a stalled poll.
VREG_STEP_MV = 10
VREG_MASK = 0x07ff


def transfer(*parts):
    try:
        data = subprocess.check_output(["i2ctransfer", "-y", "5", *parts],
                                       text=True, timeout=2, stderr=subprocess.PIPE)
        return bytes(int(x, 16) for x in data.split())
    except ValueError as error:
        raise RuntimeError("I2C 寄存器输出无效") from error


def read_charger(reg, count):
    for delay in (0, .02, .06):
        if delay:
            time.sleep(delay)
        try:
            data = transfer("w1@0x6b", hex(reg), f"r{count}")
            if len(data) != count:
                raise RuntimeError("充电芯片寄存器读取长度异常")
            return data
        except subprocess.CalledProcessError as error:
            last_error = error
    raise last_error


def read(reg, count=1, *, signed=False):
    return int.from_bytes(read_charger(reg, count), "big", signed=signed)


def check_chip():
    if Path("/sys/bus/i2c/devices/5-006b/driver").exists() or read(0x48) >> 3 != 1:
        raise RuntimeError("充电芯片暂不可用")


def enable_discharge_measurement():
    control = read(0x14)
    if not control & 0x20:
        transfer("w2@0x6b", "0x14", hex(control | 0x20))
        if not read(0x14) & 0x20:
            raise RuntimeError("放电测量开关读回失败")


def configure_adc_resolution():
    control = read(0x2e)
    if control & ADC_SAMPLE_MASK:
        transfer("w2@0x6b", "0x2e", hex(control & ~ADC_SAMPLE_MASK))
        control = read(0x2e)
        if control & ADC_SAMPLE_MASK:
            raise RuntimeError("ADC 高分辨率档读回失败")
    return control


def _load_adc_state():
    try:
        state = json.loads(ADC_STATE.read_text())
    except (OSError, ValueError):
        return {}
    return state if isinstance(state, dict) else {}


def _save_adc_state(state):
    try:
        with tempfile.NamedTemporaryFile(mode="w", dir=ADC_STATE.parent, delete=False) as stream:
            temporary = Path(stream.name)
            try:
                json.dump(state, stream)
                stream.flush()
                os.replace(temporary, ADC_STATE)
            finally:
                temporary.unlink(missing_ok=True)
    except OSError:
        return False
    return True


def _configure_adc_averaging(present, state):
    if present and "discharge" in state:
        del state["discharge"]
        _save_adc_state(state)

    control = configure_adc_resolution()
    saved = state.get("averaging")
    if type(saved) is not int or saved not in (0, ADC_AVG):
        saved = None
    requested = control & ~ADC_AVERAGING_MASK
    if present:
        requested = control if saved is None else requested | saved
    changed = requested != control
    if not present and saved is None:
        # Record even an off preference, so a later charger reset cannot replace it.
        state["averaging"] = control & ADC_AVG
        if not _save_adc_state(state) and changed:
            raise RuntimeError("无法保存 ADC 平均配置")
    if changed:
        transfer("w2@0x6b", "0x2e", hex(requested))
        control = read(0x2e)
        if control & ADC_AVERAGING_MASK != requested & ADC_AVERAGING_MASK:
            raise RuntimeError("ADC 平均配置读回失败")
    if present and saved is not None:
        del state["averaging"]
        _save_adc_state(state)
    return control, not present and changed


def _smooth_discharge(raw, state):
    now = time.monotonic()
    power = raw
    try:
        previous_time, previous_power = state["discharge"]
        elapsed = now - previous_time
        if (0 <= elapsed <= MAX_DISCHARGE_GAP and 0 < previous_power < math.inf
                and abs(raw - previous_power) * 5 <= previous_power):
            alpha = -math.expm1(-elapsed / DISCHARGE_TIME_CONSTANT)
            power = previous_power + alpha * (raw - previous_power)
    except (KeyError, TypeError, ValueError, OverflowError):
        pass
    state["discharge"] = [now, power]
    _save_adc_state(state)
    return round(power)


def compensated_charge_target(profile, target, maximum, pair, identity):
    """Resolve *one* fixed setpoint from commissioned data; never from live VREG.

    Legacy profiles already carry an absolute target (potentially manually trimmed).
    Only an explicitly commissioned, serial-bound profile supplies an untrimmed
    baseline. A gauge gain alone does not prove error in the analog CV regulator.
    """
    data = profile.get("vreg_commissioning")
    if "vreg_commissioning" not in profile:
        return target
    if not isinstance(data, dict):
        raise RuntimeError("充电标定配置无效")
    nominal = data.get("nominal_millivolts")
    if type(nominal) is not int or not 10000 <= nominal <= min(maximum, 13990) or nominal % 10:
        raise RuntimeError("校准充电策略的基础电压未通过校验")
    target = min(target, nominal)
    if (not identity or data.get("serial") != identity[0] or
            data.get("silicon_sha256") != identity[1] or pair is None):
        return target
    if not isinstance(pair, (tuple, list)) or len(pair) != 2:
        return target
    ref, adc = pair
    ceiling = data.get("safe_register_ceiling_millivolts")
    verified_max = data.get("verified_pack_max_millivolts")
    cv_reg = data.get("cv_register_millivolts")
    cv_adc = data.get("cv_adc_millivolts")
    cv_meter = data.get("cv_meter_millivolts")
    if any(type(v) is not int for v in (ref, adc, nominal, ceiling, verified_max,
                                        cv_reg, cv_adc, cv_meter)):
        return target
    if not (8000 <= ref <= 13200 and 8000 <= adc <= 13200 and
            95*adc <= 100*ref <= 105*adc and
            data.get("calibration_pair") == [ref, adc] and
            10000 <= nominal <= 13990 and nominal % VREG_STEP_MV == 0 and
            cv_reg == nominal and abs(cv_adc - nominal) <= 30 and
            abs(cv_meter - nominal) <= 300 and
            abs(cv_meter*adc - cv_adc*ref) <= 30*adc and
            data.get("stable_cv_verified") is True and
            data.get("pack_rating_verified") is True and
            nominal <= ceiling <= verified_max <= maximum):
        return target
    # Integer cross-products avoid rounding a 79.9 mV discrepancy up to 80.
    gauge_error_numerator = nominal*(adc-ref)
    terminal_error = nominal-cv_meter
    if (abs(gauge_error_numerator) < 80*adc or abs(terminal_error) < 80
            or gauge_error_numerator*terminal_error <= 0):
        candidate = nominal
    else:
        # Do not correct more than either source supports. Magnitude rounds
        # *towards zero*, avoiding overcorrection on an 80–99 mV discrepancy.
        magnitude = min(100, abs(gauge_error_numerator)//adc, abs(terminal_error))
        trim = magnitude // VREG_STEP_MV * VREG_STEP_MV
        candidate = nominal + (trim if terminal_error > 0 else -trim)
    # Raw programmed AND predicted physical voltage must meet the independently
    # established safety envelope. The commissioned register ceiling must already
    # account for pack specification, analog tolerance and instrument uncertainty.
    safe_limit = min(ceiling, verified_max, maximum, 13990)
    safe_limit = min(safe_limit, verified_max*adc//ref)
    capped = min(candidate, safe_limit)//VREG_STEP_MV*VREG_STEP_MV
    if capped < max(10000, nominal-100):
        raise RuntimeError("充电限制与已核验的电池安全余量不兼容")
    return capped


def reset_safe_charge_profile(profile):
    """Retire a commissioned trim under the existing exclusive charger lock.

    Called before config replacement; error => abort reset, keep evidence. Before
    commissioning existed the target was a manually set absolute value, not an
    automatic trim. Do not program the chip for a fresh or legacy-only reset.
    """
    if not isinstance(profile, dict) or "vreg_commissioning" not in profile:
        return None
    c = profile["vreg_commissioning"]
    identity = calibration_identity()
    if not isinstance(c, dict) or not identity or (c.get("serial"), c.get("silicon_sha256")) != identity:
        raise RuntimeError("无法核验原充电标定设备，已保留配置")
    nominal, ceiling, pack = (c.get(k) for k in ("nominal_millivolts",
                              "safe_register_ceiling_millivolts", "verified_pack_max_millivolts"))
    maximum = profile.get("pack_max_millivolts")
    if (not all(type(v) is int for v in (nominal, ceiling, pack, maximum))
            or c.get("pack_rating_verified") is not True
            or not 10000 <= nominal <= ceiling <= pack <= maximum
            or nominal % VREG_STEP_MV or nominal > 13990):
        raise RuntimeError("无法核验原电池安全上限，已保留配置")
    check_chip()
    if read(0x0a) & 0xc0 != 0x80:
        raise RuntimeError("芯片不是预期 3S 配置，已保留原标定")
    before = read(0x01, 2) & VREG_MASK
    desired = nominal//VREG_STEP_MV
    if not 10000 <= before*VREG_STEP_MV <= min(nominal+100, ceiling, pack, 13990):
        raise RuntimeError("当前充电寄存器不在原标定范围内，未修改")
    if before > desired:
        transfer("w3@0x6b", "0x01", hex(desired >> 8), hex(desired & 0xff))
        if read(0x01, 2) & VREG_MASK != desired:
            raise RuntimeError("降低已补偿充电电压后读回失败，已保留原配置")
    # A conservative target may be below nominal from an earlier downward trim
    # or reset. New normal polling must not increase that voltage either.
    return {"target_millivolts":min(desired,before)*VREG_STEP_MV, "pack_max_millivolts":pack}


def configured_charge_target():
    profile = load_device_charge_profile()
    if profile is None:
        return None
    target = profile.get("target_millivolts") if isinstance(profile, dict) else None
    maximum = profile.get("pack_max_millivolts") if isinstance(profile, dict) else None
    if (type(target) is not int or type(maximum) is not int
            or not 3000 <= target <= min(maximum, 18800) or target % VREG_STEP_MV):
        raise RuntimeError("充电目标电压超出电池规格或不符合寄存器步进")

    if "vreg_commissioning" not in profile:
        return target
    return compensated_charge_target(profile, target, maximum, load_voltage_calibration_pair(),
                                     calibration_identity())


def apply_charge_voltage():
    target = configured_charge_target()
    if target is None:
        return None
    code = target // VREG_STEP_MV
    if read(0x01, 2) & VREG_MASK != code:
        if read(0x0a) & 0xc0 != 0x80:
            raise RuntimeError("充电芯片与本机 3S 电池配置不匹配")
        transfer("w3@0x6b", "0x01", hex(code >> 8), hex(code & 0xff))
        if read(0x01, 2) & VREG_MASK != code:
            raise RuntimeError("充电目标电压读回失败")
    return target


def maintain_charger_configuration():
    watchdog = read(0x10)
    if watchdog & 0x07:
        transfer("w2@0x6b", "0x10", hex(watchdog | 0x08))
    termination = read(0x09)
    if termination & 0x1f != TERMINATION_CODE:
        # Bit 6 resets the charger. Never echo it into an ITERM write.
        transfer("w2@0x6b", "0x09", hex((termination & 0x20) | TERMINATION_CODE))
        if read(0x09) & 0x1f != TERMINATION_CODE:
            raise RuntimeError("充电截止电流读回失败")
    return apply_charge_voltage()


def configure():
    ensure_device_power_config()
    check_chip()
    enable_discharge_measurement()
    target = maintain_charger_configuration()
    control, _ = _configure_adc_averaging(bool(read(0x1b) & CHARGER_INPUT_MASK), _load_adc_state())
    adc_sample = (control & ADC_SAMPLE_MASK) >> 4
    result = {"discharge_measurement": True, "adc_sample": adc_sample,
              "termination_milliamps": TERMINATION_CODE * TERMINATION_STEP_MA,
              "termination_enabled": bool(read(0x0f) & 0x02)}
    if target is not None:
        result["charge_target_millivolts"] = target
    return result


def battery_voltage(*, fresh=False, control=None):
    if control is None:
        control = configure_adc_resolution()
    if fresh or not control & 0x80:
        # A fresh one-shot sample is independent of any running average.
        acquisition = control & ~ADC_AVERAGING_MASK if fresh else control
        request = acquisition | 0xc0
        completed = False
        try:
            if control & 0x80:
                transfer("w2@0x6b", "0x2e", hex(control & ~0x80))
            transfer("w2@0x6b", "0x2e", hex(request))
            for _ in range(25):
                time.sleep(.05)
                if not read(0x2e) & 0x80:
                    completed = True
                    break
            else:
                raise RuntimeError("ADC 转换超时")
            mv = read(0x3b, 2)
        finally:
            if not completed or request & ~0x80 != control:
                transfer("w2@0x6b", "0x2e", hex(control))
    else:
        mv = read(0x3b, 2)
    if not 8000 <= mv <= 13200:
        raise RuntimeError("电池电压采样无效")
    return mv


def calibration_factor(reference, raw):
    if any(type(mv) is not int or not 8000 <= mv <= 13200 for mv in (reference, raw)):
        raise ValueError("请输入 8.000–13.200 V 的电池母线实测电压")
    factor = reference / raw
    if not 0.95 <= factor <= 1.05:
        raise ValueError("实测值与 ADC 读数相差超过 5%，请核对测点和单位")
    return factor


def calibration_identity():
    # Same chip and base36 encoding as "About this device". The full silicon ID
    # fingerprint also prevents a truncated display-serial collision.
    try:
        chip = CHIP_ID.read_text(encoding="ascii").strip("\x00 \t\r\n").lower()
    except (OSError, UnicodeError):
        return None
    if len(chip) != 32 or any(c not in "0123456789abcdef" for c in chip):
        return None
    n = int(chip, 16)
    if n in (0, (1 << 128) - 1):
        return None
    serial = ""
    while n:
        n, digit = divmod(n, 36)
        serial = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[digit] + serial
    if len(serial) < 10:
        return None
    return serial[-10:], hashlib.sha256(chip.encode("ascii")).hexdigest()


def _read_local_file(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        st = os.fstat(stream.fileno())
        if not stat.S_ISREG(st.st_mode) or st.st_mode & 0o022 or st.st_uid != os.geteuid():
            raise ValueError("校准配置权限无效")
        data = stream.read(4097)
        if len(data) > 4096:
            raise ValueError("校准配置过大")
    return data


def _parse_record(data):
    def unique(entries):
        result = {}
        for key, value in entries:
            if key in result:
                raise ValueError("设备电源配置出现重复字段")
            result[key] = value
        return result
    obj = json.loads(data, object_pairs_hook=unique)
    if not isinstance(obj, dict):
        raise ValueError("设备电源配置格式无效")
    return obj


def _default_record(identity):
    return {"schema": 2, "device_serial": identity[0], "chip_id_sha256": identity[1],
            "measurement": None, "charge_profile": None}


def _matched_record():
    identity = calibration_identity()
    if not identity:
        raise ValueError("无法读取本机身份")
    profile = _parse_record(_read_local_file(DEVICE_POWER_CONFIG))
    if (type(profile.get("schema")) is not int or profile["schema"] != 2
            or (profile.get("device_serial"), profile.get("chip_id_sha256")) != identity):
        raise ValueError("设备电源配置身份不匹配")
    return profile


def load_device_charge_profile():
    try:
        profile = _matched_record()["charge_profile"]
        return profile if isinstance(profile, dict) else None
    except (OSError, ValueError, KeyError, TypeError, RecursionError):
        return None


def load_voltage_calibration_pair():
    """Validated (physical mV, ADC mV); no measurement means unity, never trim."""
    try:
        m = _matched_record()["measurement"]
        pair = m["reference_millivolts"], m["adc_millivolts"]
        calibration_factor(*pair)
        return pair
    except (OSError, ValueError, KeyError, TypeError, RecursionError):
        return None


def load_voltage_calibration():
    pair = load_voltage_calibration_pair()
    return calibration_factor(*pair) if pair else 1.0


def _sync_config_dir():
    parent = os.open(DEVICE_POWER_CONFIG.parent, os.O_DIRECTORY | os.O_RDONLY)
    try:
        os.fsync(parent)
    finally:
        os.close(parent)


def _write_record(profile, *, replace=False, before_replace=lambda: None):
    with tempfile.NamedTemporaryFile(mode="w", dir=DEVICE_POWER_CONFIG.parent, delete=False) as stream:
        temporary = Path(stream.name)
        try:
            json.dump(profile, stream)
            stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
            before_replace()
            if replace:
                os.replace(temporary, DEVICE_POWER_CONFIG)
            else:
                # Atomic no-replace: no boot or migration can overwrite an
                # existing file (including a damaged, foreign or newer one).
                os.link(temporary, DEVICE_POWER_CONFIG)
            _sync_config_dir()
        finally:
            temporary.unlink(missing_ok=True)


def ensure_device_power_config():
    """Initialize only completely fresh hosts, never repair/claim existing files."""
    if os.path.lexists(DEVICE_POWER_CONFIG):
        try:
            existing = _matched_record()
        except (OSError, ValueError, KeyError, TypeError, RecursionError):
            return
        if existing.get("factory_reset_pending") is True:
            _finish_factory_power_reset(existing)
        return
    if any(os.path.lexists(p) for p in (VOLTAGE_CALIBRATION, CHARGE_PROFILE)):
        return
    identity = calibration_identity()
    if identity:
        DEVICE_POWER_CONFIG.parent.mkdir(parents=True, exist_ok=True, mode=0o755)
        try:
            _write_record(_default_record(identity))
        except FileExistsError:
            pass


def _legacy_bytes(path, expected_sha256):
    if expected_sha256 == "-":
        if os.path.lexists(path):
            raise ValueError("旧文件仍存在，不能按缺失迁移")
        return None
    data = _read_local_file(path)
    if hashlib.sha256(data).hexdigest() != expected_sha256:
        raise ValueError("原配置文件与迁移记录不匹配")
    return data


def migrate_device_power(serial, chip_hash, calibration_digest, charge_digest):
    # CLI holds the same flock as measurement and recalibration.
    identity = calibration_identity()
    if not identity or identity != (serial, chip_hash):
        raise ValueError("本机身份与迁移记录不匹配")
    def originals():
        return (_legacy_bytes(VOLTAGE_CALIBRATION, calibration_digest),
                _legacy_bytes(CHARGE_PROFILE, charge_digest))
    measure_data, charge_data = originals()
    if measure_data is charge_data is None:
        raise ValueError("无旧配置可迁移")
    host = _default_record(identity)
    if measure_data is not None:
        m = _parse_record(measure_data)
        if set(m) != {"reference_millivolts", "adc_millivolts"}:
            raise ValueError("不是未绑定的旧版校准文件")
        calibration_factor(m["reference_millivolts"], m["adc_millivolts"])
        host["measurement"] = m
    if charge_data is not None:
        c = _parse_record(charge_data)
        # Old format contained no commissioning evidence. Never manufacture
        # meter evidence or pack approval from the old numeric maximum.
        if set(c) != {"target_millivolts","pack_max_millivolts"}:
            raise ValueError("不是可迁移的旧版充电配置")
        target, maximum = c["target_millivolts"], c["pack_max_millivolts"]
        if (type(target) is not int or type(maximum) is not int or
                not 3000 <= target <= maximum <= 18800 or target % VREG_STEP_MV):
            raise ValueError("旧版充电参数无效")
        host["charge_profile"] = c
    _write_record(host, before_replace=originals)
    return host


def _finish_factory_power_reset(pending):
    # The marker is inside the durable new record, so the new loader never
    # reads retired calibration. Retrying unlinks/finishing is idempotent.
    if pending.get("factory_reset_pending") is not True or pending.get("measurement") is not None:
        raise ValueError("无效的出厂重置恢复记录；未清理旧文件")
    final = dict(pending)
    del final["factory_reset_pending"]
    try:
        VOLTAGE_CALIBRATION.unlink(missing_ok=True)
        CHARGE_PROFILE.unlink(missing_ok=True)
        SOC_STATE.unlink(missing_ok=True)
        _sync_config_dir()
        _write_record(final, replace=True)
    except (OSError, ValueError) as e:
        raise RuntimeError("新电池配置已生效，但旧数据清理未确认；请重试或重启以继续，暂勿回滚。") from e
    return {"reset": True, "voltage_calibration_factor": 1.0}


def reset_device_power_config():
    identity = calibration_identity()
    if not identity:
        raise ValueError("无法核实本机身份，未重置电池校准")
    host = _default_record(identity)
    # Do not erase an unreadable/foreign profile that may explain a different
    # live VREG. A known-null fresh record and a corrupt file are not equivalent.
    if os.path.lexists(DEVICE_POWER_CONFIG):
        record = _matched_record()
        if record.get("factory_reset_pending") is True:
            return _finish_factory_power_reset(record)
        if "charge_profile" not in record or (record["charge_profile"] is not None
                                              and not isinstance(record["charge_profile"], dict)):
            raise ValueError("设备充电配置损坏，未执行出厂重置")
        current = record["charge_profile"]
    else:
        current = None
    if current is not None:
        host["charge_profile"] = reset_safe_charge_profile(current)
    DEVICE_POWER_CONFIG.parent.mkdir(parents=True, exist_ok=True, mode=0o755)
    # Commit new effective config and intent *before* removing any old data.
    # Failed hardware validation, write or ENOSPC leaves legacy originals
    # intact. After a crash a committed marker resumes cleanup at startup.
    host["factory_reset_pending"] = True
    _write_record(host, replace=True)
    return _finish_factory_power_reset(host)


def require_battery_power():
    if read(0x1b) & CHARGER_INPUT_MASK:
        raise RuntimeError("请拔掉充电器后再校准")


def calibrate_voltage(reference):
    check_chip()
    require_battery_power()
    # Ensure VBAT is enabled before requesting a dedicated conversion.
    disabled = read(0x2f)
    if disabled & 0x10:
        transfer("w2@0x6b", "0x2f", hex(disabled & ~0x10))
    raw = battery_voltage(fresh=True)
    factor = calibration_factor(reference, raw)
    # Never accidentally bind old or foreign data during a manual Qt write.
    ensure_device_power_config()
    record = _matched_record()
    record["measurement"] = {"reference_millivolts": reference, "adc_millivolts": raw}
    _write_record(record, replace=True, before_replace=require_battery_power)
    return dict(record["measurement"], device_serial=record["device_serial"],
                voltage_calibration_factor=factor)


def battery_measurements(present, *, fresh=False):
    state = _load_adc_state()
    current_available = True
    try:
        control, averaging_cleared = _configure_adc_averaging(present, state)
    except (OSError, RuntimeError, subprocess.SubprocessError):
        current_available = False
        control, averaging_cleared = configure_adc_resolution(), False
    try:
        enable_discharge_measurement()
    except (OSError, RuntimeError, subprocess.SubprocessError):
        current_available = current_available and present
    disabled = read(0x2f)
    if disabled & 0x50:  # Restore both VBAT and IBAT after a charger reset.
        try:
            transfer("w2@0x6b", "0x2f", hex(disabled & ~0x50))
            disabled = read(0x2f)
        except (OSError, RuntimeError, subprocess.SubprocessError):
            if disabled & 0x10:
                raise
            current_available = False
    if disabled & 0x10:
        raise RuntimeError("电池电压 ADC 通道未开启")
    raw = battery_voltage(fresh=fresh or averaging_cleared, control=control)
    factor = load_voltage_calibration()
    mv = round(raw * factor)
    if not fresh and estimate(mv) == 0:
        raw = battery_voltage(fresh=True, control=control)
        mv = round(raw * factor)
    result = {"millivolts": mv, "adc_millivolts": raw,
              "voltage_calibration_factor": factor, "estimate": estimate(mv)}
    if not current_available or disabled & 0x40:
        return result
    try:
        ma = read(0x33, 2, signed=True)
    except (OSError, RuntimeError, subprocess.SubprocessError):
        return result
    if not present and ma > UNPLUGGED_DISCHARGE_THRESHOLD_MA:
        # The R414's measured discharge cluster starts at -150 mA on battery.
        result["adc_milliamps"] = ma
        return result
    if -8000 <= ma <= 8000:
        result["battery_milliamps"] = ma
        if present:
            result["charge_milliamps"] = max(0, ma)
            result["charge_milliwatts"] = round(mv * max(0, ma) / 1000)
        discharge = round(mv * max(0, -ma) / 1000)
        if not present:
            result["raw_discharge_milliwatts"] = discharge
            discharge = _smooth_discharge(discharge, state)
        result["discharge_milliwatts"] = discharge
    return result


def estimate(mv):
    # Approximate resting voltage of the common 3S lithium-ion pack.
    curve = [(3200, 0), (3500, 5), (3650, 15), (3750, 35),
             (3830, 55), (3950, 75), (4080, 90), (4200, 100)]
    cell = mv / 3
    for (lo, a), (hi, b) in zip(curve, curve[1:]):
        if cell <= hi:
            return round(a + (b-a)*max(0, (cell-lo)/(hi-lo)))
    return 100


def estimate_soc(sample, *, now=None):
    """Integrate signed battery current and hold the estimate across power transitions."""
    if now is None:
        now = time.monotonic()
    try:
        previous = json.loads(SOC_STATE.read_text())
        percent = float(previous["percent"])
        elapsed = now - float(previous["time"])
        if not math.isfinite(percent) or not 0 <= percent <= 100 or not elapsed >= 0:
            raise ValueError
    except (OSError, ValueError, KeyError, TypeError, OverflowError):
        previous = {}
        percent = sample.get("estimate")
        elapsed = 0
    if percent is None:
        return None

    connected = sample["connected"]
    same_source = connected == previous.get("connected")
    voltage_estimate = sample.get("estimate")
    current = sample.get("battery_milliamps") if voltage_estimate is not None else None
    previous_current = previous.get("current")
    continuous = (0 < elapsed <= MAX_INTEGRATION_GAP and same_source
                  and type(current) is int and type(previous_current) is int)
    rest_seconds = full_seconds = 0.
    if continuous:
        average_ma = (current + previous_current) / 2
        percent += average_ma * elapsed * 100 / (3600 * CAPACITY_MAH)
        if not connected and max(abs(current), abs(previous_current)) <= 30:
            rest_seconds = previous.get("rest_seconds", 0) + elapsed
            if rest_seconds >= 120:
                correction = min(elapsed / 60, abs(voltage_estimate - percent))
                percent += math.copysign(correction, voltage_estimate - percent)

        target = sample.get("charge_target_millivolts", 12600)
        if (sample["complete"] and previous.get("complete") and -20 <= current <= 120
                and sample.get("millivolts", 0) >= target - 300):
            full_seconds = previous.get("full_seconds", 0) + elapsed
            if full_seconds >= 15:
                percent += min(elapsed / 20, max(0., 100 - percent))

    percent = max(0., min(100., percent))
    # Latch a contradicted full estimate across missing ADC samples and plug changes.
    # Clear it only on confirmed full or when the coulomb estimate drops clearly below 100%.
    unreliable = bool(previous.get("soc_unreliable"))
    if sample["complete"] or percent <= 98:
        unreliable = False
    else:
        target = sample.get("charge_target_millivolts")
        if type(target) is not int:
            try:
                target = configured_charge_target()
            except (OSError, RuntimeError):
                target = None
        volts = (sample.get("adc_millivolts"), sample.get("millivolts"))
        if all(type(v) is int for v in volts):
            if type(target) is int:
                # Beyond the full-confirmation band plus normal post-charge relaxation.
                unreliable |= max(volts) < target - 600
            else:
                # No charge profile: use only a strongly contradictory existing 3S curve.
                unreliable |= estimate(max(volts)) <= 75
    recovery = previous.get("soc_recovery")
    estimated = not previous or bool(previous.get("soc_voltage_estimated"))
    if sample["complete"]:
        estimated = False
    if unreliable:
        voltage = sample.get("millivolts")
        raw = sample.get("adc_millivolts")
        if (type(voltage) is int and type(raw) is int and type(current) is int
                and type(voltage_estimate) is int and 0 <= voltage_estimate <= 95
                and 8000 <= voltage <= 13200 and 8000 <= raw <= 13200
                and 0.95 <= voltage / raw <= 1.05):
            if (not isinstance(recovery, dict) or recovery.get("connected") != connected
                    or not 0 < now - recovery.get("last", now) <= MAX_INTEGRATION_GAP
                    or abs(voltage - recovery.get("voltage", voltage)) > 120):
                recovery = {"connected": connected, "first": now, "last": now,
                            "voltage": voltage, "count": 1}
            elif now - recovery["last"] >= 1:
                recovery.update(last=now, count=recovery["count"]+1)
            if recovery["count"] >= 3 and now - recovery["first"] >= 4:
                # Under load/charge this is an estimate, not open-circuit state.
                # Save the corrected integrator seed, not merely a display override.
                percent = float(min(voltage_estimate, 95))
                unreliable = False
                estimated = True
                recovery = None
        elif (not isinstance(recovery, dict) or recovery.get("connected") != connected
              or now - recovery.get("last", now) > MAX_INTEGRATION_GAP):
            recovery = None
    else:
        recovery = None
    if estimated:
        sample["soc_voltage_estimated"] = True
    witnessed_full = bool(sample["complete"] or previous.get("witnessed_full"))
    if unreliable or round(percent) < 100:
        witnessed_full = bool(sample["complete"])
    if unreliable:
        sample["soc_unreliable"] = True
    snapshot = {"percent": percent, "time": now, "current": current, "connected": connected,
                "complete": sample["complete"], "rest_seconds": rest_seconds,
                "full_seconds": full_seconds, "soc_unreliable": unreliable,
                "witnessed_full": witnessed_full, "soc_recovery": recovery,
                "soc_voltage_estimated": estimated}
    # A missed poll can use the two measured endpoints once a new reading arrives.
    if current is None and same_source and elapsed <= MAX_INTEGRATION_GAP and type(previous_current) is int:
        snapshot.update(time=previous["time"], current=previous_current)
    try:
        with tempfile.NamedTemporaryFile(mode="w", dir=SOC_STATE.parent, delete=False) as stream:
            temporary = Path(stream.name)
            try:
                json.dump(snapshot, stream)
                stream.flush()
                os.replace(temporary, SOC_STATE)
            finally:
                temporary.unlink(missing_ok=True)
    except OSError:
        pass
    return min(round(percent), 100 if witnessed_full else 99)


def protocol_reading():
    attempts = []
    for address in ("0x22", "0x23"):
        try:
            flags, = transfer("w1@" + address, "0x09", "r1")
        except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
            attempts.append({"address": address, "error": str(error)})
            continue
        labels = [label for bit, label in ((4, "USB PD EPR"), (3, "USB PD"), (2, "QC 3.0"),
                  (1, "QC 2.0"), (0, "BC 1.2")) if flags & (1 << bit)]
        return {"chip": "CH224A", "bus": 5, "address": address, "register": "0x09",
                "raw": flags, "protocols": labels, "label": labels[0] if labels else "无快充协议",
                "attempts": attempts}
    return {"chip": "CH224A", "bus": 5, "register": "0x09", "raw": None,
            "protocols": [], "label": "暂未读到协议", "attempts": attempts}


def protocol():
    return protocol_reading()["label"]


def confirmed_full(sample, phase):
    # A hardware termination is not a fuel gauge. Use the verified pack profile,
    # live VREG, battery ADC and terminal current. This check never writes registers.
    if not sample["connected"] or phase != 7:
        return False
    target = sample.get("charge_target_millivolts")
    raw = sample.get("adc_millivolts")
    voltage = sample.get("millivolts")
    current = sample.get("battery_milliamps")
    if any(type(v) is not int for v in (target, raw, voltage, current)):
        return False
    if not (-20 <= current <= 120 and all(abs(v - target) <= 300 for v in (raw, voltage))):
        return False
    try:
        return (read(0x01, 2) & VREG_MASK) * VREG_STEP_MV == target
    except (OSError, RuntimeError, subprocess.SubprocessError):
        return False


def charge_state(present, phase, battery_milliamps, complete=False):
    if not present:
        return "电池供电", False
    if phase == 7:
        return ("已充满" if complete else "芯片报告充电结束 · 满电未确认"), False
    names = ["已接入 · 未充电", "涓流充电", "预充电", "恒流充电", "恒压充电",
             "状态未知", "补充充电", "已充满"]
    charging_phase = phase in (1, 2, 3, 4, 6)
    charging = charging_phase if battery_milliamps is None else battery_milliamps > 0
    if not charging:
        return "电池没有在充电", False
    return names[phase] if charging_phase else "正在充电", True


def sample(*, startup=False):
    if startup:
        ensure_device_power_config()
    check_chip()
    status, stage = read_charger(0x1b, 2)
    present = bool(status & CHARGER_INPUT_MASK)
    phase = stage >> 5
    result = {"connected": present, "charger_phase": phase, "hardware_terminated": present and phase == 7,
              "calibration_allowed": not bool(status & CHARGER_INPUT_MASK),
              "protocol": protocol() if present else "未接入"}
    if present:
        try:
            target = maintain_charger_configuration()
            if type(target) is int:
                result["charge_target_millivolts"] = target
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            result["charger_configuration_error"] = str(error)
    try:
        measurements = battery_measurements(present, fresh=True) if startup else battery_measurements(present)
        result.update(measurements)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        result["battery_adc_error"] = str(error)
    result["complete"] = confirmed_full(result, phase)
    soc = estimate_soc(result)
    if soc is not None and not result.get("soc_unreliable"):
        result["soc_estimate"] = soc
    label, charging = charge_state(present, phase, result.get("battery_milliamps"), result["complete"])
    result.update(status=label, charging=charging,
                  external_power_only=present and not charging and not result["complete"])
    return result


if __name__ == "__main__":
    try:
        with open("/run/phaseone-battery-adc.lock", "a") as lock:
            args = sys.argv[1:]
            if args == ["--factory-reset-device-power"]:
                deadline = time.monotonic() + 8
                while True:
                    try:
                        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                        break
                    except BlockingIOError:
                        if time.monotonic() >= deadline:
                            raise RuntimeError("电池服务正忙；未执行出厂重置")
                        time.sleep(0.10)
            else:
                fcntl.flock(lock, fcntl.LOCK_EX)
            if args == ["--configure"]:
                print(json.dumps(configure()))
            elif args == ["--startup"]:
                print(json.dumps(sample(startup=True), ensure_ascii=False))
            elif len(args) == 5 and args[0] == "--migrate-device-power":
                print(json.dumps(migrate_device_power(*args[1:]), ensure_ascii=False))
            elif args == ["--factory-reset-device-power"]:
                print(json.dumps(reset_device_power_config(), ensure_ascii=False))
            elif len(args) == 2 and args[0] == "--calibrate-voltage":
                print(json.dumps(calibrate_voltage(int(args[1])), ensure_ascii=False))
            elif args:
                raise ValueError("无效的电池服务命令")
            else:
                print(json.dumps(sample(), ensure_ascii=False))
    except Exception as error:
        print(json.dumps({"error": str(error)}, ensure_ascii=False))
        if sys.argv[1:]:
            raise SystemExit(1)
