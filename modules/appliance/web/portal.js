"use strict";

const $ = id => document.getElementById(id);
const modes = [["continuous", "连续"], ["single", "单张"], ["off", "关闭后背"]];
// Until the board supplies an explicit preference, follow this browser's OS.
const systemTheme = window.matchMedia?.("(prefers-color-scheme: light)");
let boardLight;
function applyTheme() {
  document.body.dataset.theme = (boardLight ?? systemTheme?.matches) ? "light" : "dark";
}
systemTheme?.addEventListener?.("change", applyTheme);
applyTheme();
let paired = false;
let awaitingPairedState = false;
let visible = location.hash === "#album" ? "album" : "capture";
let medium = "internal";
const catalogs = new Map();
let activeGallery;
let latest;
let pendingLatest;
const latestPages = new Map();
let captureRequest = 0;
let captureCatalogKey;
let latestLoading = false;
let state;
let working = false;
let statusRequest;
let sessionVersion = 0;
let transportVersion = 0;
let freshUntil = -Infinity;
let freshnessTimer;
const stateFreshMs = 3500;
const readDeadlineMs = 6000;
const mutationDeadlineMs = 6500;
let lastCatalog = -Infinity;
let customWB = false;
const connectionLabels = {
  connected: "后背已连接", disconnected: "后背未连接", reconnecting: "正在重新连接机身",
  stale: "状态已过期", loading: "后背预位中", armed: "后背已预位", failure: "后背预位失败"
};
const captureLabels = {
  receiving: "正在接收 RAW", queued: "RAW 已接收 · 等待处理", transcoding: "正在转码 JPEG",
  preview: "正在生成预览", saving: "正在保存照片"
};
const captureFailureLabels = {
  receiving: "RAW 接收失败", queued: "照片处理失败", transcoding: "JPEG 转码失败",
  preview: "预览生成失败", saving: "照片保存失败"
};
const savedLabels = {jpeg: "JPEG 已保存", raw: "RAW 已保存"};
const captureSuccessMs = 1800;
const captureFreshMs = 5000;
let captureView;
let captureTimer;
const armLoadingMs = 480;
let linkStatus = "disconnected";
let armAttempt;
let controlsOpener;
const controlsDialog = $("controls-dialog");
const controlScroll = controlsDialog.firstElementChild;
const visualViewport = window.visualViewport;

async function api(path, data, controller = new AbortController()) {
  const mutation = data !== undefined;
  const version = sessionVersion;
  const options = {cache: "no-store", signal: controller.signal};
  if (mutation) {
    options.method = "POST";
    options.headers = {"Content-Type": "application/json"};
    options.body = JSON.stringify(data);
  }
  let timer;
  const deadline = new Promise((_, reject) => {
    timer = setTimeout(() => {
      reject(new Error("请求超时"));
      controller.abort();
    }, mutation ? mutationDeadlineMs : readDeadlineMs);
  });
  const read = async () => {
    const response = await fetch(path, options);
    const result = await response.json();
    if (!response.ok) {
      const error = new Error(result.error || "请求未完成");
      error.status = response.status;
      error.unavailable = result.unavailable;
      throw error;
    }
    return result;
  };
  try {
    return await Promise.race([read(), deadline]);
  } catch (error) {
    if (error.status === 401 && path !== "/api/state" && version === sessionVersion) session(false);
    throw error;
  } finally {
    clearTimeout(timer);
  }
}

function session(active) {
  if (!active) {
    boardLight = undefined;
    applyTheme();
    awaitingPairedState = false;
    clearOperationUnknown();
  }
  if (!active && paired) {
    sessionVersion++;
    cancelStatusRead();
    clearTimeout(freshnessTimer);
    freshUntil = -Infinity;
    catalogs.clear();
    activeGallery = undefined;
    latestPages.clear();
    captureCatalogKey = undefined;
    captureRequest++;
    latestLoading = false;
    showLatest();
    captureView = undefined;
    clearTimeout(captureTimer);
    resetArm("disconnected");
  }
  paired = active;
  syncStatusNotice();
  $("pair").hidden = active;
  $("tabs").hidden = !active;
  $("capture").hidden = !active || visible !== "capture";
  $("album").hidden = !active || visible !== "album";
  if (!active) {
    if (controlsDialog.open) dismissControls();
    if ($("photo-dialog").open) closePhoto();
  }
}

function statusFresh() {
  return !document.hidden && performance.now() < freshUntil;
}

function syncStatusNotice() {
  const message = paired && !statusFresh() ? connectionLabels.stale : "";
  for (const notice of document.querySelectorAll("[data-status-notice]")) {
    if (!notice.closest(".connection") && notice.textContent !== message) notice.textContent = message;
  }
  $("pair-submit").disabled = working || (awaitingPairedState && Boolean(statusRequest));
}

function expireStatus() {
  clearTimeout(freshnessTimer);
  freshUntil = -Infinity;
  if (paired) render(state);
}

function acceptState(next) {
  if (!Array.isArray(next?.white_balances) || !Array.isArray(next.isos)) throw new Error("状态响应无效");
  clearOperationUnknown();
  clearTimeout(freshnessTimer);
  freshUntil = performance.now() + stateFreshMs;
  freshnessTimer = setTimeout(expireStatus, stateFreshMs);
  render(next, true);
}

function cancelStatusRead() {
  statusRequest?.abort();
  statusRequest = undefined;
}

function interruptStatus() {
  // A control response from before this interruption cannot restore freshness.
  transportVersion++;
  cancelStatusRead();
  expireStatus();
}

function beginMutation() {
  working = true;
  // A read started before the mutation must never reconcile its outcome.
  cancelStatusRead();
  syncStatusNotice();
}

class OptionWheel {
  constructor(element, apply) {
    this.element = element;
    this.track = element.firstElementChild;
    this.items = [];
    this.position = 0;
    this.selected = 0;
    this.pitch = 46;
    this.apply = apply;
    element.onpointerdown = event => {
      if (!this.enabled || event.button !== 0 || this.pointer !== undefined) return;
      this.clearScroll();
      this.pointer = event.pointerId;
      this.startY = event.clientY;
      this.startPosition = this.position;
      this.track.classList.add("dragging");
      element.setPointerCapture(event.pointerId);
    };
    element.onpointermove = event => {
      if (event.pointerId === this.pointer) this.move(this.startPosition + (this.startY - event.clientY) / this.pitch);
    };
    element.onpointerup = event => {
      if (event.pointerId !== this.pointer) return;
      this.stopDrag();
      const y = event.clientY - element.getBoundingClientRect().top - 1.5 * this.pitch;
      this.commit(Math.abs(event.clientY - this.startY) < 6 ? this.startPosition + y / this.pitch : this.position);
    };
    element.onpointercancel = element.onlostpointercapture = event => {
      if (event.pointerId === this.pointer) {
        this.stopDrag();
        this.move(this.selected);
      }
    };
    element.addEventListener("wheel", event => {
      if (!this.enabled || event.deltaY === 0) return;
      event.preventDefault();
      if (this.pointer !== undefined) return;
      this.clearScroll();
      this.move(this.position + Math.sign(event.deltaY));
      this.scrollTimer = setTimeout(() => {
        this.scrollTimer = undefined;
        this.commit(this.position);
      }, 135);
    }, {passive: false});
    element.onkeydown = event => {
      if (!this.enabled) return;
      const key = {ArrowUp: this.selected - 1, ArrowDown: this.selected + 1,
        Home: 0, End: this.items.length - 1}[event.key];
      if (key === undefined) return;
      event.preventDefault();
      this.clearScroll();
      this.commit(key);
    };
  }
  clearScroll() {
    clearTimeout(this.scrollTimer);
    this.scrollTimer = undefined;
  }
  stopDrag() {
    this.pointer = undefined;
    this.track.classList.remove("dragging");
  }
  move(position) {
    this.position = Math.max(0, Math.min(position, this.items.length - 1));
    this.track.style.transform = "translateY(" + (-this.position * this.pitch) + "px)";
    Array.from(this.track.children).forEach((row, index) => row.toggleAttribute("selected", index === Math.round(this.position)));
  }
  commit(position) {
    const next = Math.max(0, Math.min(Math.round(position), this.items.length - 1));
    if (this.enabled && this.items[next] && !this.items[next].disabled && next !== this.selected) {
      this.move(next);
      this.apply(this.items[next].id);
    } else {
      this.move(this.selected);
    }
  }
  sync(items, selected, enabled) {
    const signature = JSON.stringify(items);
    if (this.signature !== signature) {
      this.signature = signature;
      this.items = items;
      this.clearScroll();
      this.stopDrag();
      this.track.replaceChildren(...(items.length ? items : [{label: "—"}]).map(item => {
        const row = document.createElement("div");
        row.className = "wheel-option";
        if (item.disabled) row.setAttribute("aria-disabled", "true");
        row.textContent = item.label;
        return row;
      }));
    }
    this.selected = Math.max(0, items.findIndex(item => item.id === selected));
    this.enabled = enabled && items.some(item => !item.disabled);
    this.element.setAttribute("aria-disabled", String(!this.enabled));
    this.element.setAttribute("aria-valuemin", "0");
    this.element.setAttribute("aria-valuemax", String(Math.max(0, items.length - 1)));
    this.element.setAttribute("aria-valuenow", String(this.selected));
    this.element.setAttribute("aria-valuetext", items[this.selected]?.label || "—");
    if (!this.enabled) {
      this.clearScroll();
      this.stopDrag();
    }
    if (this.pointer === undefined && this.scrollTimer === undefined) this.move(this.selected);
  }
}

const isoWheel = new OptionWheel($("iso-wheel"), value => setControl("iso", Number(value)));
const wbWheel = new OptionWheel($("wb-wheel"), value => {
  customWB = value === "custom-temperature";
  if (customWB) render(state);
  else setControl("wb", value);
});

const armHoldMs = 650;
const singleHolds = [];

function singleHold(button) {
  let press;
  let frame;
  let deadline;
  const fill = document.createElement("span");
  fill.className = "arm-fill";
  fill.setAttribute("aria-hidden", "true");
  button.prepend(fill);

  function stop(complete = false) {
    if (!press) return;
    cancelAnimationFrame(frame);
    clearTimeout(deadline);
    press = undefined;
    if (complete) {
      fill.style.setProperty("--held", "1");
      fill.dataset.phase = "complete";
    } else {
      delete fill.dataset.phase;
    }
  }

  function tick(now) {
    if (!held()) return stop();
    const fraction = Math.max(0, Math.min(1, (now - press.start) / armHoldMs));
    fill.style.setProperty("--held", fraction);
    frame = requestAnimationFrame(tick);
  }

  function finish() {
    if (!held()) return stop();
    const remaining = armHoldMs - (performance.now() - press.start);
    if (remaining > 0) {
      deadline = setTimeout(finish, remaining);
      return;
    }
    stop(true);
    setControl("arm");
  }

  function start(input, event) {
    if (press || button.disabled) return false;
    press = {input, start: performance.now(), x: event.clientX, y: event.clientY, arm: state.arm_allowed};
    fill.style.setProperty("--held", "0");
    delete fill.dataset.phase;
    if (press.arm) {
      fill.dataset.phase = "holding";
      frame = requestAnimationFrame(tick);
      deadline = setTimeout(finish, armHoldMs);
    }
    return true;
  }

  function held() {
    return press && paired && !button.disabled && button.offsetWidth > 0 &&
      (typeof press.input !== "number" || button.hasPointerCapture(press.input));
  }

  function release(input) {
    if (press?.input !== input) return;
    if (!held()) return stop();
    if (press.arm && performance.now() - press.start >= armHoldMs) return finish();
    stop();
    setControl("mode", "single");
  }

  button.onpointerdown = event => {
    if (event.isPrimary && event.button === 0 && start(event.pointerId, event)) button.setPointerCapture(event.pointerId);
  };
  button.onpointermove = event => {
    if (press?.input === event.pointerId && Math.hypot(event.clientX - press.x, event.clientY - press.y) > 18) stop();
  };
  button.onpointerup = event => release(event.pointerId);
  button.onpointercancel = button.onlostpointercapture = event => {
    if (press?.input === event.pointerId) stop();
  };
  button.onkeydown = event => {
    if (event.key !== " " && event.key !== "Enter") return;
    event.preventDefault();
    if (!event.repeat) start(event.key, event);
  };
  button.onkeyup = event => {
    if (event.key !== " " && event.key !== "Enter") return;
    event.preventDefault();
    release(event.key);
  };
  // Pointer and keyboard gestures above own their release; a synthetic activation selects Single.
  button.onclick = event => {
    if (!event.detail && !event.pointerType) setControl("mode", "single");
  };
  button.oncontextmenu = event => event.preventDefault();
  button.addEventListener("selectstart", event => event.preventDefault());
  button.onblur = () => stop();
  window.addEventListener("blur", () => stop());
  window.addEventListener("scroll", () => stop(), {capture: true, passive: true});
  document.addEventListener("visibilitychange", () => { if (document.hidden) stop(); });
  fill.onanimationend = () => {
    if (fill.dataset.phase !== "complete") return;
    delete fill.dataset.phase;
    const dialog = button.closest("dialog");
    if (dialog?.open) dialog.close();
  };
  fill.onanimationcancel = () => {
    if (fill.dataset.phase === "complete") delete fill.dataset.phase;
  };
  singleHolds.push(() => { if (button.disabled || (press?.arm && !state.arm_allowed)) stop(); });
}

for (const container of [$("mobile-modes"), $("desktop-modes")]) {
  for (const [mode, label] of modes) {
    const button = document.createElement("button");
    const caption = document.createElement("span");
    caption.textContent = label;
    button.append(caption);
    button.dataset.mode = mode;
    if (mode === "single") {
      button.setAttribute("aria-describedby", "arm-gesture");
      singleHold(button);
    } else {
      button.onclick = () => {
        if (mode === "off") {
          if (window.confirm("关闭后背供电？这将停止接收照片。")) setControl("mode", mode, {confirmed: true});
        } else {
          setControl("mode", mode);
        }
      };
    }
    container.append(button);
  }
}

function setConnection(status, label = connectionLabels[status], detail = "", key = "") {
  const connection = $("connection");
  if (connection.dataset.status !== status) connection.dataset.status = status;
  if ($("connection-label").textContent !== label) $("connection-label").textContent = label;
  if (connection.dataset.result !== key) {
    connection.dataset.result = key;
    $("arm-details").open = false;
  }
  $("arm-details").hidden = !detail;
  if ($("arm-detail").textContent !== detail) $("arm-detail").textContent = detail;
}

function resetArm(status = linkStatus) {
  clearTimeout(armAttempt?.timer);
  armAttempt = undefined;
  linkStatus = status;
  drawConnection();
}

function safeFailure(detail) {
  // Keep the error context, but omit path-like text, including paths that contain spaces.
  return (detail || "").replace(/(^|[^\p{L}\p{N}_])(?:[A-Za-z]:[\\/]|[\\/]{1,2}|\.{1,2}\/)[^\s/"'<>\\][^\r\n"'<>，。；（）]*/gu, "$1〔路径已隐藏〕")
    .replace(/[\p{Cc}\p{Cf}]/gu, " ").trim().slice(0, 360)
    || "请检查后背与存储，然后重试。";
}

function captureCursor(snapshot) {
  if (typeof snapshot?.epoch !== "string" || !/^\d+$/.test(snapshot.revision)) return undefined;
  return {epoch: snapshot.epoch, revision: BigInt(snapshot.revision)};
}

function captureStatus(snapshot, previous, now) {
  const cursor = captureCursor(snapshot);
  if (!cursor) return undefined;
  const sameRun = previous?.epoch === cursor.epoch;
  if (sameRun && cursor.revision < previous.revision) return previous;
  const view = {...cursor, active: snapshot.active};
  const result = snapshot.result;
  if (view.active || !result || !/^\d+$/.test(result.revision)) return view;
  if (sameRun && previous.result?.revision === result.revision) {
    view.result = previous.result;
  } else if (sameRun && BigInt(result.revision) > previous.revision &&
      (result.outcome !== "saved" || result.age_ms < captureFreshMs)) {
    view.result = {...result, until: result.outcome === "saved" ? now + captureSuccessMs : Infinity};
  }
  return view;
}

function drawConnection() {
  if (paired && !statusFresh()) return setConnection("stale");
  if (linkStatus === "reconnecting" || state?.mode === "off") return setConnection(linkStatus);
  const active = captureView?.active;
  const result = captureView?.result;
  if (active && captureLabels[active.phase]) return setConnection("loading", captureLabels[active.phase]);
  if (armAttempt?.kind === "pending" || armAttempt?.kind === "settling") return setConnection("loading");
  if (armAttempt?.kind === "unknown" && statusFresh() && state.arm_status === "pending") {
    return setConnection(linkStatus, connectionLabels.loading);
  }
  if (armAttempt?.kind === "failure") return setConnection("failure", undefined, armAttempt.detail, "arm");
  if (result?.outcome === "failed" || result?.outcome === "cancelled") {
    const label = result.outcome === "cancelled" ? "拍摄已取消" : captureFailureLabels[result.phase] || "照片处理失败";
    return setConnection("failure", label, safeFailure(result.detail), `${captureView.epoch}:${result.id}`);
  }
  if (captureView && state?.arm_status === "failed") return setConnection("failure", undefined, safeFailure(state.failure), "arm");
  if (result?.outcome === "saved" && savedLabels[result.kind] && performance.now() < result.until) {
    return setConnection("success", savedLabels[result.kind], "", `${captureView.epoch}:${result.id}`);
  }
  if (armAttempt?.kind === "success") return setConnection("armed");
  setConnection(linkStatus);
}

function armResult(attempt, success, detail) {
  if (armAttempt !== attempt || !["pending", "unknown"].includes(attempt?.kind)) return;
  const unknown = attempt.kind === "unknown";
  attempt.kind = "settling";
  const showResult = () => {
    if (armAttempt !== attempt) return;
    attempt.kind = success ? "success" : "failure";
    attempt.detail = success ? "" : safeFailure(detail);
    drawConnection();
    if (success) attempt.timer = setTimeout(() => resetArm(), 1800);
  };
  const delay = armLoadingMs - (performance.now() - attempt.started);
  if (!success && !unknown && delay > 0) attempt.timer = setTimeout(showResult, delay);
  else showResult();
}

function observeConnection(next, captureAdvanced) {
  linkStatus = next.model ? "connected" : "disconnected";
  if (captureAdvanced || !armAttempt || !next.model || next.mode !== "single" || armAttempt.model !== next.model) {
    resetArm();
  } else if (next.arm_status === "ready" || next.arm_status === "finished") {
    armResult(armAttempt, true);
  } else if (next.arm_status === "failed") {
    armResult(armAttempt, false, next.failure);
  } else if (armAttempt.kind === "unknown" && next.arm_status === "idle") {
    resetArm();
  }
}

function render(next, fromBoard = false) {
  state = next;
  if (fromBoard) {
    const previousResult = captureView?.result;
    captureView = captureStatus(next.capture, captureView, performance.now());
    const resultChanged = captureView?.result !== previousResult;
    if (resultChanged) {
      clearTimeout(captureTimer);
      if (captureView?.result?.outcome === "saved") captureTimer = setTimeout(drawConnection, captureSuccessMs);
    }
    observeConnection(next, captureView?.active || (resultChanged && captureView?.result));
  }
  drawConnection();
  syncStatusNotice();
  const fresh = statusFresh();
  const blocked = working || !fresh;
  const home = state.home || {};
  const iso = state.iso > 0 ? state.iso : "—";
  const balances = state.white_balances.map(item => ({...item, disabled: item.id === "locked"}));
  const balance = balances.find(item => item.id === state.wb_id)?.label || "—";
  const photoActive = fresh && !captureView && ["接收 RAW", "保存照片", "转码 JPEG", "生成预览"].includes(state.work);
  const photoFailed = !captureView && ["接收失败", "照片处理失败"].includes(state.work);
  const modeLabel = state.mode === "continuous" ? "连续拍摄" : state.mode === "off" ? "关闭后背" : "单张拍摄";
  if (fromBoard && typeof home.light === "boolean") {
    boardLight = home.light;
    applyTheme();
  }
  $("back-title").textContent = home.back_title || state.model || "未连接";
  $("back-detail").textContent = home.back_detail || balance + "\nISO " + iso;
  $("work-title").textContent = photoActive || photoFailed ? state.work : modeLabel;
  $("work-detail").textContent = photoActive ? home.work_detail || modeLabel : "拍摄模式";
  $("assist-detail").textContent = home.assist || "—";
  $("screen-detail").textContent = home.screen || "—";
  $("storage-title").textContent = home.storage_title || "—";
  $("storage-detail").textContent = home.storage_detail || "";
  $("storage-capsule").classList.toggle("fault", Boolean(home.storage_fault));
  $("battery-title").textContent = state.battery >= 0 ? state.battery + "%" : "—";
  $("battery-fill").setAttribute("width", Math.max(0, Math.min(100, state.battery || 0)) * 0.2);
  $("battery-capsule").classList.toggle("low", state.battery >= 0 && state.battery < 20);
  $("battery-capsule").classList.toggle("charging", Boolean(home.charging));
  $("bolt").toggleAttribute("hidden", !home.charging);
  $("waiting-detail").textContent = state.model ? state.model + " 已连接，拍摄后自动显示" : "请连接后背，准备好后开始接收";
  const photoWork = home.work_busy && photoActive
    ? [state.work, home.work_detail].filter(Boolean).join(" · ") : "";
  if ($("mobile-work").textContent !== photoWork) $("mobile-work").textContent = photoWork;
  $("mobile-work").hidden = !photoWork;
  for (const button of document.querySelectorAll("[data-mode]")) {
    const mode = button.dataset.mode;
    button.setAttribute("aria-pressed", String(state.mode === mode));
    button.disabled = blocked || !state.mode_allowed || (mode === "off" && state.off_allowed === false);
  }
  singleHolds.forEach(sync => sync());
  $("iso-value").textContent = iso;
  $("wb-value").textContent = balance;
  $("iso").disabled = $("choose-iso").disabled = blocked || !state.iso_allowed;
  $("wb").disabled = $("choose-wb").disabled = blocked || !state.wb_allowed;
  $("desktop-camera").disabled = blocked || (!state.iso_allowed && !state.wb_allowed);
  $("desktop-mode").disabled = blocked || !state.mode_allowed;
  isoWheel.sync(state.isos.map(value => ({id: String(value), label: String(value)})), String(iso), !blocked && state.iso_allowed);
  wbWheel.sync(balances, customWB ? "custom-temperature" : state.wb_id, !blocked && state.wb_allowed);
  $("wb-custom").hidden = $("wb-panel").hidden || !(customWB || state.wb_id === "custom-temperature");
  $("wb-custom").querySelector("button").disabled = blocked || !state.wb_allowed;
  if (!$("controls-dialog").open) {
    $("temperature").value = state.temperature;
    $("tint").value = state.tint;
  }
  const backFailure = photoFailed && state.failure;
  const caption = $("control-error");
  if (!working && backFailure && (!caption.textContent || caption.dataset.kind === "backend")) {
    const detail = safeFailure(backFailure);
    if (caption.textContent !== detail) errorMessage(detail, "backend");
  } else if (!backFailure && caption.dataset.kind === "backend") {
    errorMessage("");
  }
}

function errorMessage(message, kind = "control") {
  const caption = $("control-error");
  caption.textContent = message;
  if (message) caption.dataset.kind = kind;
  else delete caption.dataset.kind;
  $("panel-error").textContent = message;
}

function clearOperationUnknown() {
  if ($("control-error").dataset.kind === "unknown") errorMessage("");
}

function selectControl(target) {
  controlsDialog.dataset.target = target;
  $("control-title").textContent = {mode: "拍摄模式", iso: "ISO", wb: "白平衡"}[target];
  $("desktop-modes").hidden = target !== "mode";
  for (const choice of ["iso", "wb"]) {
    $(choice + "-panel").hidden = choice !== target;
    $("choose-" + choice).setAttribute("aria-pressed", String(choice === target));
  }
  render(state);
}

function controlPanel(target, opener) {
  customWB = false;
  controlsOpener = opener;
  const parameters = target !== "mode";
  const picker = opener === $("desktop-camera");
  controlsDialog.classList.toggle("parameter-sheet", parameters);
  $("parameter-picker").hidden = !picker;
  $("panel-error").textContent = "";
  selectControl(target);
  controlsDialog.showModal();
  if (parameters) {
    controlScroll.scrollTop = 0;
    updateSheetViewport();
    $(picker ? "choose-" + target : target + "-wheel").focus();
  }
}

function updateSheetViewport() {
  if (!visualViewport || !controlsDialog.open || !controlsDialog.classList.contains("parameter-sheet")) return;
  // The keyboard may resize only the visual viewport, while fixed positioning still uses the layout viewport.
  const bottom = document.documentElement.clientHeight - visualViewport.height - visualViewport.offsetTop;
  controlsDialog.style.setProperty("--sheet-viewport-height", `${visualViewport.height}px`);
  controlsDialog.style.setProperty("--sheet-viewport-bottom", `${Math.max(0, bottom)}px`);
  const focused = document.activeElement;
  if (!controlScroll.contains(focused)) return;
  const view = controlScroll.getBoundingClientRect();
  const item = focused.getBoundingClientRect();
  if (item.bottom > view.bottom) controlScroll.scrollTop += item.bottom - view.bottom + 8;
  else if (item.top < view.top) controlScroll.scrollTop -= view.top - item.top + 8;
}

function dismissControls() {
  if (!controlsDialog.classList.contains("parameter-sheet")) {
    controlsDialog.close();
    return;
  }
  if (controlsDialog.classList.contains("closing")) return;
  // If opening is interrupted, slide out from the current position.
  controlsDialog.style.setProperty("--sheet-exit-transform", getComputedStyle(controlsDialog).transform);
  controlsDialog.style.setProperty("--sheet-exit-opacity", getComputedStyle(controlsDialog, "::backdrop").opacity);
  controlsDialog.classList.add("closing");
  const exit = controlsDialog.getAnimations().find(animation => animation.animationName === "sheet-out");
  const finish = () => {
    controlsDialog.close();
    controlsDialog.classList.remove("closing");
    controlsDialog.style.removeProperty("--sheet-exit-transform");
    controlsDialog.style.removeProperty("--sheet-exit-opacity");
  };
  if (exit) exit.finished.then(finish, finish);
  else finish();
}

function onControlBackdrop(event) {
  if (event.target !== controlsDialog) return false;
  const bounds = controlsDialog.getBoundingClientRect();
  return event.clientX < bounds.left || event.clientX >= bounds.right ||
    event.clientY < bounds.top || event.clientY >= bounds.bottom;
}

async function setControl(action, value, extra = {}) {
  if (!paired || working || !statusFresh()) return;
  if (!state[action + "_allowed"] || (action === "mode" && value === "single" && state.mode === "single") ||
      (action === "mode" && value === "off" && (state.off_allowed === false || !extra.confirmed))) return;
  const focusedSingle = document.activeElement?.dataset.mode === "single" ? document.activeElement : undefined;
  const fallback = focusedSingle?.closest("dialog") ? controlsOpener : undefined;
  const transport = transportVersion;
  beginMutation();
  let attempt;
  if (action === "arm") {
    resetArm();
    if (captureView?.result?.outcome === "saved") delete captureView.result;
    attempt = armAttempt = {kind: "pending", started: performance.now(), model: state.model};
  } else if (action === "mode") {
    resetArm();
  }
  errorMessage("");
  render(state);
  try {
    const response = await api("/api/control", {action, value, ...extra});
    if (response.error) throw new Error(response.error);
    working = false;
    if (!paired) return;
    customWB = false;
    if (transport === transportVersion && !document.hidden) acceptState(response);
  } catch (error) {
    working = false;
    if (!paired) return;
    if (!(error.status >= 400 && error.status < 500)) {
      if (armAttempt === attempt && attempt) attempt.kind = "unknown";
      errorMessage("操作结果未确认，请查看当前状态", "unknown");
      expireStatus();
      return;
    }
    if (action === "arm") {
      armResult(attempt, false, error.message);
    } else {
      errorMessage(safeFailure(error.message));
    }
    render(state);
  } finally {
    syncStatusNotice();
    if (paired && focusedSingle && document.activeElement === document.body) {
      if (focusedSingle.offsetWidth) focusedSingle.focus();
      else if (fallback?.offsetWidth) fallback.focus();
    }
    if (paired) refresh();
  }
}

function photoButton(photo) {
  const button = document.createElement("button");
  const placeholder = $("waiting").firstElementChild.cloneNode(true);
  const image = document.createElement("img");
  image.alt = "";
  image.loading = "lazy";
  image.decoding = "async";
  image.onerror = () => { image.hidden = true; };
  image.src = photo.urls.thumb;
  button.dataset.photo = photo.id;
  button.append(placeholder, image);
  return button;
}

function addPhoto(catalog, photo, tile) {
  const date = new Date(photo.date);
  const key = date.toDateString();
  if (catalog.dateGroup?.key !== key) {
    const section = document.createElement("section");
    const heading = document.createElement("h2");
    const today = new Date();
    const yesterday = new Date();
    yesterday.setDate(today.getDate() - 1);
    heading.textContent = key === today.toDateString() ? "今天" : key === yesterday.toDateString()
      ? "昨天" : Number.isNaN(+date) ? "日期未知" : new Intl.DateTimeFormat("zh-CN", {dateStyle: "long"}).format(date);
    const tiles = document.createElement("div");
    tiles.className = "tiles";
    section.className = "photo-date";
    section.append(heading, tiles);
    catalog.grid.append(section);
    catalog.dateGroup = {key, tiles};
  }
  const button = tile || photoButton(photo);
  button.setAttribute("aria-label", photo.name);
  button.title = photo.name;
  button.onclick = () => openPhoto(photo, catalog.source);
  catalog.dateGroup.tiles.append(button);
  catalog.photos.push(photo);
}

function catalogFor(source) {
  if (!catalogs.has(source)) {
    catalogs.set(source, {source, grid: document.createElement("div"), photos: [], scroll: 0});
  }
  return catalogs.get(source);
}

function galleryVisible(catalog) {
  return paired && visible === "album" && activeGallery === catalog;
}

function galleryStatus(catalog) {
  if (!galleryVisible(catalog)) return;
  $("refresh-album").disabled = Boolean(catalog.loading);
  $("more").hidden = !catalog.retry && !catalog.more;
  $("more").disabled = Boolean(catalog.loading);
  $("more").textContent = catalog.retry ? "重试" : "载入更多";
  $("album-status").textContent = catalog.loading && (!catalog.background || !catalog.snapshot) ? "加载照片…" :
    catalog.error || (catalog.photos.length ? "" : "此存储没有可用照片");
}

function showGallery() {
  if (activeGallery && activeGallery.source !== medium) activeGallery.scroll = window.scrollY;
  activeGallery = catalogFor(medium);
  $("grid").replaceChildren(activeGallery.grid);
  window.scrollTo(0, activeGallery.scroll);
  galleryStatus(activeGallery);
  gallery("check");
}

function catalogPage(source, snapshot, offset, refresh = false, latestOnly = false) {
  const query = new URLSearchParams({medium: source, offset, snapshot: snapshot || ""});
  if (refresh) query.set("refresh", "1");
  if (latestOnly) query.set("limit", "1");
  return api("/api/photos?" + query);
}

function gallery(action, catalog = activeGallery, pageBudget) {
  if (!catalog) return;
  if (!catalog.loading) catalog.loading = loadGallery(catalog, action, pageBudget);
  galleryStatus(catalog);
  return catalog.loading;
}

async function loadGallery(catalog, action, pageBudget = {remaining: Infinity}) {
  const append = action === "more";
  const photoRevision = state?.photo_revision;
  const newCapture = catalog.photoRevision !== undefined && catalog.photoRevision !== photoRevision;
  const readPage = (snapshot, offset, refresh) => {
    pageBudget.remaining--;
    return catalogPage(catalog.source, snapshot, offset, refresh);
  };
  catalog.background = action === "poll";
  try {
    let page = await readPage(catalog.snapshot, append ? catalog.photos.length : 0,
      action === "refresh" || (!append && newCapture));
    if (catalogs.get(catalog.source) !== catalog) return;
    if (!page.unchanged) {
      if (append && !page.reset && page.snapshot === catalog.snapshot) {
        if (page.more && !page.photos.length) throw new Error("照片列表已变化，请重试");
        page.photos.forEach(photo => addPhoto(catalog, photo));
      } else {
        if (append && !page.reset) {
          if (!pageBudget.remaining) return;
          page = await readPage("", 0);
        }
        const depth = catalog.photos.length;
        const version = page.snapshot;
        let photos = [...page.photos];
        while (page.more && photos.length < depth && pageBudget.remaining) {
          page = await readPage(version, photos.length);
          if (page.reset) {
            photos = [...page.photos];
            break;
          }
          if (page.snapshot !== version || !page.photos.length) throw new Error("照片列表已变化，请重试");
          photos = photos.concat(page.photos);
        }
        if (catalogs.get(catalog.source) !== catalog) return;
        const visibleNow = galleryVisible(catalog);
        const top = visibleNow ? window.scrollY : catalog.scroll;
        const tiles = [...catalog.grid.querySelectorAll("[data-photo]")];
        const knownTiles = new Map(tiles.map(tile => [tile.dataset.photo, tile]));
        const headerBottom = $("album-tools").getBoundingClientRect().bottom;
        const anchor = visibleNow && tiles.find(tile => tile.getBoundingClientRect().bottom > headerBottom);
        const anchorTop = anchor?.getBoundingClientRect().top;
        catalog.grid = document.createElement("div");
        catalog.photos = [];
        catalog.dateGroup = undefined;
        photos.forEach(photo => addPhoto(catalog, photo, knownTiles.get(photo.id)));
        if (visibleNow) {
          $("grid").replaceChildren(catalog.grid);
          const target = anchor && catalog.grid.contains(anchor) && anchor;
          window.scrollTo(0, target ? window.scrollY + target.getBoundingClientRect().top - anchorTop : top);
        }
      }
      catalog.snapshot = page.snapshot;
      catalog.more = page.more;
    }
    if (!append) catalog.photoRevision = photoRevision;
    if (action === "refresh" || catalog.retry) {
      for (const image of catalog.grid.querySelectorAll("img[hidden]")) {
        const url = image.src;
        image.removeAttribute("src");
        image.hidden = false;
        image.src = url;
      }
    }
    catalog.error = catalog.retry = undefined;
  } catch (error) {
    if (catalogs.get(catalog.source) !== catalog) return;
    if (error.unavailable) {
      catalog.snapshot = catalog.dateGroup = undefined;
      catalog.photos = [];
      catalog.scroll = 0;
      catalog.more = false;
      catalog.grid.replaceChildren();
    }
    catalog.error = error.status ? safeFailure(error.message) : "照片加载失败，请重试";
    catalog.retry = error.unavailable ? "refresh" : action;
  } finally {
    catalog.checkedAt = performance.now();
    catalog.loading = undefined;
    galleryStatus(catalog);
    if (currentPhoto?.source === catalog.source) syncPhotoNavigation();
  }
}

function showLatest(match, image) {
  pendingLatest = undefined;
  latest = match;
  $("latest-name").textContent = match?.photo.name || "";
  $("latest-error").textContent = "";
  $("latest-open").hidden = !match;
  $("waiting").hidden = Boolean(match);
  $("latest-open").replaceChildren(...(image ? [image] : []));
}

function loadImage(url, name, ready, failed) {
  const image = new Image();
  image.alt = name;
  image.decoding = "async";
  image.onload = () => {
    image.onload = image.onerror = null;
    image.decode().then(() => ready(image), failed);
  };
  image.onerror = () => {
    image.onload = image.onerror = null;
    failed();
  };
  image.src = url;
  return image;
}

async function capturePhotos(force) {
  const request = ++captureRequest;
  const selected = state.medium;
  const sources = selected === "both" ? ["internal", "sd"] : [selected === "sd" ? "sd" : "internal"];
  const results = await Promise.allSettled(sources.map(async source => {
    let page = latestPages.get(source);
    try {
      const result = await catalogPage(source, page?.snapshot, 0, force, true);
      if (!result.unchanged) page = result;
      if (request === captureRequest) latestPages.set(source, page);
    } catch (error) {
      if (error.unavailable && request === captureRequest) latestPages.delete(source);
      throw error;
    }
    return page.photos[0] && {photo: page.photos[0], source};
  }));
  if (request !== captureRequest || selected !== state.medium) return;
  const available = results.filter(result => result.status === "fulfilled");
  if (!available.length) {
    if (results.every(result => result.reason.unavailable)) showLatest();
    throw results[0].reason;
  }
  const match = available.map(result => result.value).filter(Boolean).sort((a, b) => b.photo.date - a.photo.date)[0];
  if (!match) {
    const retry = results.find(result => result.status === "rejected" && !result.reason.unavailable);
    if (retry) throw retry.reason;
    return showLatest();
  }
  if (match.photo.id === latest?.photo.id && match.source === latest.source) {
    pendingLatest = undefined;
    $("latest-error").textContent = "";
    return;
  }
  if (match.photo.id === pendingLatest?.photo.id && match.source === pendingLatest.source &&
      selected === pendingLatest.selected) return;
  match.selected = selected;
  pendingLatest = match;
  loadImage(match.photo.urls.preview, match.photo.name, image => {
    if (pendingLatest !== match) return;
    pendingLatest = undefined;
    if (state.medium === selected) showLatest(match, image);
  }, () => {
    if (pendingLatest !== match) return;
    pendingLatest = undefined;
    if (state.medium === selected) $("latest-error").textContent = "预览暂不可用，将自动重试";
  });
}

function show() {
  const nextView = location.hash === "#album" ? "album" : "capture";
  if (visible !== nextView && photoDialog.open) closePhoto();
  if (visible === "album" && activeGallery && !$("album").hidden) activeGallery.scroll = window.scrollY;
  visible = nextView;
  for (const tab of ["capture", "album"]) {
    if (visible === tab) $(tab + "-tab").setAttribute("aria-current", "page");
    else $(tab + "-tab").removeAttribute("aria-current");
  }
  session(paired);
  if (!paired) return;
  if (visible === "album") showGallery();
  else {
    window.scrollTo(0, 0);
    lastCatalog = -Infinity;
    refresh();
  }
}

function navigate(view) {
  if (visible !== view) location.hash = view === "album" ? "album" : "";
}

async function refreshLatest(key) {
  if (latestLoading || (key === captureCatalogKey && performance.now() - lastCatalog < 12000)) return;
  latestLoading = true;
  lastCatalog = performance.now();
  const force = captureCatalogKey !== undefined && key !== captureCatalogKey;
  const request = captureRequest + 1;
  try {
    await capturePhotos(force);
  } catch (error) {
    if (request === captureRequest) $("latest-error").textContent = error.message;
  } finally {
    if (request === captureRequest) {
      captureCatalogKey = key;
      latestLoading = false;
    }
  }
}

async function refresh() {
  if (statusRequest || working || document.hidden) return;
  const request = statusRequest = new AbortController();
  syncStatusNotice();
  try {
    const response = await api("/api/state", undefined, request);
    if (statusRequest !== request || document.hidden) return;
    if (response.error) throw new Error(response.error);
    const newlyPaired = !paired;
    acceptState(response);
    awaitingPairedState = false;
    session(true);
    if (newlyPaired && visible === "album") showGallery();
    if (visible === "album" && activeGallery && !activeGallery.retry && !$("photo-dialog").open &&
        (performance.now() - activeGallery.checkedAt >= 20000 || activeGallery.photoRevision !== response.photo_revision)) {
      gallery("poll");
    }
    if (visible === "capture") refreshLatest(`${response.medium}:${response.photo_revision}`);
  } catch (error) {
    if (statusRequest !== request) return;
    if (error.status === 401) {
      if (awaitingPairedState) $("pair-error").textContent = "未连接，请重试";
      session(false);
    } else if (paired) expireStatus();
  } finally {
    if (statusRequest === request) statusRequest = undefined;
    syncStatusNotice();
  }
}

const stage = $("photo-stage");
const photoDialog = $("photo-dialog");
const imageLayer = $("image-layer");
const reducedPhotoMotion = matchMedia("(prefers-reduced-motion: reduce)");
const pointers = new Map();
let currentPhoto;
let photoFrame;
let photoSlide;
let forwardIntent;
let zoom = 1, imageX = 0, imageY = 0;

function fitted(image) {
  const ratio = Math.min(stage.clientWidth / image.naturalWidth, stage.clientHeight / image.naturalHeight);
  return [image.naturalWidth * ratio, image.naturalHeight * ratio];
}

function maxZoom(image) {
  const [width, height] = fitted(image);
  return Math.max(8, image.naturalWidth / width, image.naturalHeight / height);
}

function fitPhotoFrame(image, scale, x, y) {
  const [width, height] = fitted(image);
  const limitX = Math.max(0, (width * scale - stage.clientWidth) / 2);
  const limitY = Math.max(0, (height * scale - stage.clientHeight) / 2);
  x = Math.max(-limitX, Math.min(limitX, x));
  y = Math.max(-limitY, Math.min(limitY, y));
  image.style.width = width + "px";
  image.style.height = height + "px";
  image.style.transform = `translate(calc(-50% + ${x}px), calc(-50% + ${y}px)) scale(${scale})`;
  return [x, y];
}

function positionImage() {
  const image = photoFrame?.firstElementChild;
  if (!image || !stage.clientWidth || !stage.clientHeight) return;
  [imageX, imageY] = fitPhotoFrame(image, zoom, imageX, imageY);
  $("zoom-reset").textContent = Number(zoom.toFixed(1)) + "×";
  $("zoom-out").disabled = !currentPhoto.ownImage || zoom <= 1;
  $("zoom-in").disabled = !currentPhoto.ownImage || zoom >= maxZoom(image);
}

function changeZoom(next, startX = 0, startY = 0, endX = startX, endY = startY) {
  const image = photoFrame?.firstElementChild;
  if (!currentPhoto?.ownImage || !image) return;
  next = Math.max(1, Math.min(maxZoom(image), next));
  const ratio = next / zoom;
  imageX = endX - (startX - imageX) * ratio;
  imageY = endY - (startY - imageY) * ratio;
  zoom = next;
  positionImage();
}

function localPoint(event) {
  const bounds = stage.getBoundingClientRect();
  return {x: event.clientX - bounds.left - bounds.width / 2, y: event.clientY - bounds.top - bounds.height / 2};
}

function downloadLink(link, url) {
  // Production uses local paths; the standalone photo fixture uses image data URLs.
  const safe = typeof url === "string" &&
    (/^\/api\/photo\/(?:internal|sd)\/[a-z0-9_-]+\/(?:original|raw)$/i.test(url) ||
     /^data:image\/(?:jpeg|png|webp);base64,[\w+/=]+$/i.test(url));
  if (safe) {
    link.href = url;
    link.removeAttribute("tabindex");
    link.removeAttribute("aria-disabled");
  } else {
    if (photoDialog.open && document.activeElement === link) stage.focus();
    link.removeAttribute("href");
    link.tabIndex = -1;
    link.setAttribute("aria-disabled", "true");
  }
}

function photoDownloads(photo) {
  downloadLink($("save-photo"), photo?.urls.original);
  downloadLink($("save-raw"), photo?.raw ? photo.urls.raw : undefined);
}

function photoResolution(record) {
  const shown = photoFrame?.firstElementChild;
  const oldPixels = shown && !record.ownImage ? ` · 暂显示上一张：${shown.alt}` : "";
  if (record.ready) {
    $("resolution").textContent = `全分辨率 · ${shown.naturalWidth} × ${shown.naturalHeight}`;
  } else if (record.fullFailed) {
    $("resolution").textContent = record.ownImage ? "全分辨率载入失败 · 正在显示预览" : `全分辨率载入失败${oldPixels}`;
  } else {
    $("resolution").textContent = (record.ownImage ? "预览 · 正在载入全分辨率…" : "正在载入…") + oldPixels;
  }
  $("retry-photo").hidden = !record.fullFailed;
}

function discardFrame(frame) {
  frame?.firstElementChild?.removeAttribute("src");
  frame?.remove();
}

function finishPhotoSlide(slide) {
  if (photoSlide !== slide) return;
  photoSlide = undefined;
  discardFrame(slide.outgoing);
  for (const animation of slide.animations) animation.cancel();
  if (photoDialog.open && currentPhoto && !currentPhoto.started) startPhotoLoad(currentPhoto);
}
reducedPhotoMotion.addEventListener("change", event => {
  if (event.matches && photoSlide) finishPhotoSlide(photoSlide);
});

function showImage(record, image) {
  if (!record.ownImage) {
    const outgoing = photoFrame;
    const outgoingView = [zoom, imageX, imageY];
    photoFrame = document.createElement("div");
    photoFrame.className = "photo-frame";
    imageLayer.prepend(photoFrame);
    record.ownImage = true;
    $("dialog-name").textContent = record.photo.name;
    $("save-raw").hidden = !record.photo.raw;
    photoDownloads(record.photo);
    zoom = 1;
    imageX = imageY = 0;
    $("zoom-reset").disabled = false;
    photoFrame.append(image);
    positionImage();
    if (outgoing && record.direction && !reducedPhotoMotion.matches) {
      outgoing.setAttribute("aria-hidden", "true");
      const side = record.direction * 100;
      const timing = {duration: 240, easing: "cubic-bezier(.22,.61,.36,1)", fill: "both"};
      const animations = [
        outgoing.animate([{transform: "translateX(0%)"}, {transform: `translateX(${-side}%)`}], timing),
        photoFrame.animate([{transform: `translateX(${side}%)`}, {transform: "translateX(0%)"}], timing)
      ];
      const slide = photoSlide = {outgoing, outgoingView, animations};
      animations[1].onfinish = () => finishPhotoSlide(slide);
    } else {
      discardFrame(outgoing);
    }
  } else {
    const preview = photoFrame.firstElementChild;
    photoFrame.replaceChildren(image);
    preview.removeAttribute("src");
    positionImage();
  }
  photoResolution(record);
}

function fullPhoto(record) {
  if (currentPhoto !== record || !photoDialog.open) return;
  const image = loadImage(record.photo.urls.full, record.photo.name, image => {
    if (currentPhoto !== record || record.full !== image || !photoDialog.open) return;
    record.ready = true;
    cancelPhotoImage(record.thumb);
    record.thumb = undefined;
    showImage(record, image);
  }, () => {
    if (currentPhoto !== record || record.full !== image || !photoDialog.open) return;
    record.fullFailed = true;
    photoResolution(record);
  });
  record.full = image;
}

function cancelPhotoImage(image) {
  if (!image) return;
  image.onload = image.onerror = null;
  if (!image.parentNode) image.removeAttribute("src");
}

function cancelPhotoLoad(record) {
  clearTimeout(record?.fullTimer);
  cancelPhotoImage(record?.thumb);
  cancelPhotoImage(record?.full);
}

function photoNeighbors() {
  const catalog = catalogs.get(currentPhoto?.source);
  const photos = catalog?.photos || [];
  return {catalog, photos, index: photos.findIndex(photo => photo.id === currentPhoto?.photo.id)};
}

function syncPhotoNavigation() {
  const {catalog, photos, index} = photoNeighbors();
  const pending = Boolean(forwardIntent);
  const previous = $("previous-photo");
  const next = $("next-photo");
  const hasNext = index >= 0 && index + 1 < photos.length;
  const disableNext = !pending && !hasNext && !catalog?.more && !catalog?.retry && !catalog?.loading;
  if (photoDialog.open && ((index < 1 && document.activeElement === previous) ||
      (disableNext && document.activeElement === next))) stage.focus();
  previous.disabled = index < 1;
  next.disabled = disableNext;
  next.setAttribute("aria-disabled", String(pending || disableNext));
}

const nextPhotoPageLimit = 3;

async function advanceBeyondPage(record, catalog) {
  const intent = forwardIntent = {};
  const pageBudget = {remaining: nextPhotoPageLimit};
  $("photo-navigation").textContent = "正在加载下一页…";
  syncPhotoNavigation();
  try {
    const pending = catalog.loading;
    if (pending) await pending;
    // Each retry starts at the catalog's loaded offset and looks for the same photo ID.
    while (forwardIntent === intent && currentPhoto === record && photoDialog.open &&
           catalogs.get(record.source) === catalog) {
      const {photos, index} = photoNeighbors();
      if (index >= 0 && photos[index + 1]) return openPhoto(photos[index + 1], record.source, 1);
      if (catalog.error && (pending || pageBudget.remaining < nextPhotoPageLimit)) {
        $("photo-navigation").textContent = "加载失败，再按下一张重试";
        return;
      }
      if (!catalog.more && !catalog.retry) {
        $("photo-navigation").textContent = index < 0 ? "当前照片已不在列表中" : "已是最后一张";
        return;
      }
      if (!pageBudget.remaining) {
        $("photo-navigation").textContent = "照片列表已变化，再按下一张重试";
        return;
      }
      const append = catalog.more && (index >= 0 || !catalog.retry);
      await gallery(append ? "more" : catalog.retry, catalog, pageBudget);
    }
  } finally {
    if (forwardIntent === intent) {
      forwardIntent = undefined;
      syncPhotoNavigation();
    }
  }
}

function stepPhoto(direction) {
  if (!photoDialog.open || !currentPhoto || (direction > 0 && forwardIntent)) return;
  const {catalog, photos, index} = photoNeighbors();
  if (index >= 0 && photos[index + direction]) return openPhoto(photos[index + direction], currentPhoto.source, direction);
  if (direction > 0 && catalog && !$("next-photo").disabled) advanceBeyondPage(currentPhoto, catalog);
}

function openPhoto(photo, source, direction = 0) {
  if (!photoDialog.open || (currentPhoto && currentPhoto.source !== source)) clearPhoto();
  cancelPhotoLoad(currentPhoto);
  pointers.clear();
  swipe = undefined;
  const record = currentPhoto = {photo, source, direction};
  forwardIntent = undefined;
  $("dialog-name").textContent = photo.name;
  photoDownloads();
  $("save-raw").hidden = !photo.raw;
  $("photo-navigation").textContent = "";
  syncPhotoNavigation();
  if (photoFrame) photoFrame.firstElementChild.setAttribute("aria-hidden", "true");
  photoResolution(record);
  $("zoom-out").disabled = $("zoom-in").disabled = $("zoom-reset").disabled = true;
  if (!photoDialog.open) photoDialog.showModal();
  if (!photoSlide) startPhotoLoad(record);
}

function startPhotoLoad(record) {
  record.started = true;
  const {photo} = record;
  record.thumb = loadImage(photo.urls.preview, photo.name, image => {
    if (currentPhoto !== record || record.ready || !photoDialog.open) return;
    showImage(record, image);
  }, () => {});
  record.fullTimer = setTimeout(() => fullPhoto(record), 250);
}

let swipe;
stage.onpointerdown = event => {
  if (event.button !== 0 || event.target.closest("button") || pointers.size >= 2) return;
  stage.setPointerCapture(event.pointerId);
  const point = localPoint(event);
  swipe = !pointers.size && (!currentPhoto?.ownImage || zoom === 1) ? {id: event.pointerId, ...point} : undefined;
  pointers.set(event.pointerId, point);
};
stage.onpointermove = event => {
  const old = pointers.get(event.pointerId);
  if (!old) return;
  const point = localPoint(event);
  pointers.set(event.pointerId, point);
  if (!currentPhoto?.ownImage) return;
  if (pointers.size === 1) {
    imageX += point.x - old.x;
    imageY += point.y - old.y;
    positionImage();
    return;
  }
  const [, other] = Array.from(pointers.entries()).find(([id]) => id !== event.pointerId);
  const distance = Math.hypot(old.x - other.x, old.y - other.y);
  if (distance < 1) return;
  const factor = Math.hypot(point.x - other.x, point.y - other.y) / distance;
  changeZoom(zoom * factor, (old.x + other.x) / 2, (old.y + other.y) / 2,
    (point.x + other.x) / 2, (point.y + other.y) / 2);
};
stage.onpointerup = event => {
  if (swipe?.id === event.pointerId && (!currentPhoto?.ownImage || zoom === 1)) {
    const point = localPoint(event);
    const dx = point.x - swipe.x;
    if (Math.abs(dx) >= 50 && Math.abs(dx) > 1.4 * Math.abs(point.y - swipe.y)) stepPhoto(dx < 0 ? 1 : -1);
  }
  swipe = undefined;
  pointers.delete(event.pointerId);
};
stage.onpointercancel = stage.onlostpointercapture = event => {
  if (swipe?.id === event.pointerId) swipe = undefined;
  pointers.delete(event.pointerId);
};
stage.ondblclick = event => {
  if (event.target.closest("button")) return;
  const point = localPoint(event);
  changeZoom(zoom > 1 ? 1 : 2.5, point.x, point.y);
};
stage.addEventListener("wheel", event => {
  event.preventDefault();
  const point = localPoint(event);
  changeZoom(zoom * (event.deltaY < 0 ? 1.22 : 1 / 1.22), point.x, point.y);
}, {passive: false});
photoDialog.onkeydown = event => {
  if (event.key === "ArrowLeft") stepPhoto(-1);
  else if (event.key === "ArrowRight") stepPhoto(1);
  else if (event.target !== stage) return;
  else if (event.key === "+" || event.key === "=") changeZoom(zoom * 1.3);
  else if (event.key === "-") changeZoom(zoom / 1.3);
  else if (event.key === "0") changeZoom(1);
  else return;
  event.preventDefault();
};
new ResizeObserver(() => {
  positionImage();
  if (photoSlide && stage.clientWidth && stage.clientHeight) {
    fitPhotoFrame(photoSlide.outgoing.firstElementChild, ...photoSlide.outgoingView);
  }
}).observe(stage);

$("pair-form").onsubmit = async event => {
  event.preventDefault();
  if (paired || $("pair-submit").disabled) return;
  beginMutation();
  $("pair-error").textContent = "";
  try {
    const response = await api("/api/pair", {pin: $("pin").value});
    captureView = captureCursor(response.capture_cursor);
    awaitingPairedState = true;
    $("pin").value = "";
  } catch (error) {
    awaitingPairedState = !(error.status >= 400 && error.status < 500);
    $("pair-error").textContent = awaitingPairedState ? "连接结果未确认 · 正在检查" : safeFailure(error.message);
  } finally {
    working = false;
    refresh();
    syncStatusNotice();
  }
};
$("iso").onclick = event => controlPanel("iso", event.currentTarget);
$("wb").onclick = event => controlPanel("wb", event.currentTarget);
$("desktop-camera").onclick = event => controlPanel(state.iso_allowed ? "iso" : "wb", event.currentTarget);
$("desktop-mode").onclick = event => controlPanel("mode", event.currentTarget);
$("choose-iso").onclick = () => selectControl("iso");
$("choose-wb").onclick = () => selectControl("wb");
$("close-controls").onclick = $("close-mode").onclick = dismissControls;
controlsDialog.oncancel = event => {
  if (!controlsDialog.classList.contains("parameter-sheet")) return;
  event.preventDefault();
  dismissControls();
};
let backdropPressed = false;
controlsDialog.onpointerdown = event => { backdropPressed = onControlBackdrop(event); };
controlsDialog.onclick = event => {
  if (backdropPressed && controlsDialog.classList.contains("parameter-sheet") && onControlBackdrop(event)) dismissControls();
  backdropPressed = false;
};
controlsDialog.onclose = () => {
  if (controlsDialog.open) return;
  customWB = false;
  if (controlsOpener?.offsetWidth) controlsOpener.focus();
};
visualViewport?.addEventListener("resize", updateSheetViewport);
visualViewport?.addEventListener("scroll", updateSheetViewport);
$("wb-custom").onsubmit = event => {
  event.preventDefault();
  setControl("wb", "custom-temperature", {temperature: Number($("temperature").value), tint: Number($("tint").value)});
};
$("capture-tab").onclick = $("back-capture").onclick = () => navigate("capture");
$("album-tab").onclick = $("desktop-album").onclick = () => navigate("album");
$("more").onclick = () => gallery(activeGallery?.retry || "more");
$("refresh-album").onclick = () => gallery("refresh");
for (const source of ["internal", "sd"]) $(source).onclick = () => {
  if (photoDialog.open && source !== currentPhoto?.source) closePhoto();
  medium = source;
  for (const choice of ["internal", "sd"]) $(choice).setAttribute("aria-pressed", String(choice === source));
  showGallery();
};
$("latest-open").onclick = () => { if (latest) openPhoto(latest.photo, latest.source); };
function clearPhoto() {
  cancelPhotoLoad(currentPhoto);
  currentPhoto = undefined;
  forwardIntent = undefined;
  photoDownloads();
  if (photoSlide) finishPhotoSlide(photoSlide);
  discardFrame(photoFrame);
  photoFrame = undefined;
  zoom = 1;
  imageX = imageY = 0;
  $("zoom-reset").textContent = "1×";
  pointers.clear();
  swipe = undefined;
}
function closePhoto() {
  photoDialog.close();
  clearPhoto();
}
$("close-photo").onclick = closePhoto;
photoDialog.oncancel = event => {
  event.preventDefault();
  closePhoto();
};
photoDialog.onclose = () => { if (!photoDialog.open) clearPhoto(); };
$("retry-photo").onclick = () => {
  const record = currentPhoto;
  if (!record?.fullFailed) return;
  stage.focus();
  if (!record.ownImage) return openPhoto(record.photo, record.source, record.direction);
  record.fullFailed = false;
  photoResolution(record);
  fullPhoto(record);
};
$("previous-photo").onclick = () => stepPhoto(-1);
$("next-photo").onclick = () => stepPhoto(1);
$("zoom-out").onclick = () => changeZoom(zoom / 1.3);
$("zoom-in").onclick = () => changeZoom(zoom * 1.3);
$("zoom-reset").onclick = () => changeZoom(1);
window.addEventListener("hashchange", show);
history.scrollRestoration = "manual";
show();
refresh();
setInterval(() => { if (paired || awaitingPairedState) refresh(); }, 800);
document.addEventListener("visibilitychange", () => {
  if (document.hidden) interruptStatus();
  else refresh();
});
window.addEventListener("offline", () => {
  interruptStatus();
  refresh();
});
window.addEventListener("online", refresh);
