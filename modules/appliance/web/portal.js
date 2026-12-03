"use strict";

const $ = id => document.getElementById(id);
const modes = [["continuous", "连续"], ["single", "单张"], ["off", "关闭后背"]];
let paired = false;
let visible = location.hash === "#album" ? "album" : "capture";
let medium = "internal";
let offset = 0;
let galleryRequest = 0;
let dateGroup;
let latest;
let latestKey;
let state;
let revision = 0;
let working = false;
let refreshing = false;
let lastCatalog = -Infinity;
let customWB = false;

async function api(path, data) {
  const options = {cache: "no-store"};
  if (data !== undefined) {
    options.method = "POST";
    options.headers = {"Content-Type": "application/json"};
    options.body = JSON.stringify(data);
  }
  const response = await fetch(path, options);
  if (response.status === 401) session(false);
  const result = await response.json();
  if (!response.ok) throw new Error(result.error || "请求未完成");
  return result;
}

function session(active) {
  paired = active;
  $("pair").hidden = active;
  $("tabs").hidden = !active;
  $("capture").hidden = !active || visible !== "capture";
  $("album").hidden = !active || visible !== "album";
  if (!active) {
    for (const id of ["controls-dialog", "photo-dialog"]) {
      if ($(id).open) $(id).close();
    }
  }
}

function route(source, id, purpose) {
  return "/api/photo/" + encodeURIComponent(source) + "/" + encodeURIComponent(id) + "/" + purpose;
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
    element.onlostpointercapture = () => {
      if (this.pointer !== undefined) {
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

for (const container of [$("mobile-modes"), $("desktop-modes")]) {
  for (const [mode, label] of modes) {
    const button = document.createElement("button");
    button.textContent = label;
    button.dataset.mode = mode;
    button.onclick = () => mode === "single" ? setControl("single") : setControl("mode", mode);
    container.append(button);
  }
}

function render(next) {
  state = next;
  const home = state.home || {};
  const iso = state.iso > 0 ? state.iso : "—";
  const balances = state.white_balances.map(item => ({...item, disabled: item.id === "locked"}));
  const balance = balances.find(item => item.id === state.wb_id)?.label || "—";
  document.body.dataset.theme = home.light ? "light" : "dark";
  $("capture").classList.toggle("connected", Boolean(state.model));
  $("connection").textContent = state.model ? "后背已连接" : "未连接后背";
  $("back-title").textContent = home.back_title || state.model || "未连接";
  $("back-title").classList.toggle("online", Boolean(state.model));
  $("back-detail").textContent = home.back_detail || balance + "\nISO " + iso;
  $("work-title").textContent = state.work || "待拍摄";
  $("work-detail").textContent = home.work_detail || "";
  $("work-ring").style.setProperty("--work-ring", home.work_ring || "#d9dde0");
  $("work-ring").classList.toggle("busy", Boolean(home.work_busy));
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
  $("mobile-work").textContent = [state.work, home.work_detail].filter(Boolean).join(" · ");
  $("mobile-work").hidden = !home.work_busy;
  for (const button of document.querySelectorAll("[data-mode]")) {
    const mode = button.dataset.mode;
    button.setAttribute("aria-pressed", String(state.mode === mode));
    button.disabled = working || !state.mode_allowed || (mode === "single" && state.mode === "single" && !state.arm_allowed);
  }
  $("iso-value").textContent = iso;
  $("wb-value").textContent = balance;
  $("iso").disabled = working || !state.iso_allowed;
  $("wb").disabled = working || !state.wb_allowed;
  $("desktop-camera").disabled = working || (!state.iso_allowed && !state.wb_allowed);
  $("desktop-mode").disabled = working || !state.mode_allowed;
  isoWheel.sync(state.isos.map(value => ({id: String(value), label: String(value)})), String(iso), !working && state.iso_allowed);
  wbWheel.sync(balances, customWB ? "custom-temperature" : state.wb_id, !working && state.wb_allowed);
  $("wb-custom").hidden = $("wb-panel").hidden || !(customWB || state.wb_id === "custom-temperature");
  $("wb-custom").querySelector("button").disabled = working || !state.wb_allowed;
  if (!$("controls-dialog").open) {
    $("temperature").value = state.temperature;
    $("tint").value = state.tint;
  }
  if (!working && state.failure && (!$("control-error").textContent || $("control-error").dataset.backFailure)) {
    errorMessage(state.failure);
    $("control-error").dataset.backFailure = "1";
  } else if (!state.failure && $("control-error").dataset.backFailure) {
    errorMessage("");
    delete $("control-error").dataset.backFailure;
  }
}

function errorMessage(message) {
  $("control-error").textContent = message;
  $("panel-error").textContent = message;
}

function controlPanel(target) {
  customWB = false;
  $("controls-dialog").dataset.target = target;
  $("control-title").textContent = {camera: "拍摄", mode: "拍摄模式", iso: "ISO", wb: "白平衡"}[target];
  $("desktop-modes").hidden = target !== "mode";
  $("iso-panel").hidden = target === "mode" || target === "wb";
  $("wb-panel").hidden = target === "mode" || target === "iso";
  $("panel-error").textContent = "";
  render(state);
  $("controls-dialog").showModal();
}

async function setControl(action, value, extra = {}) {
  if (working) return;
  revision++;
  working = true;
  errorMessage("");
  delete $("control-error").dataset.backFailure;
  render(state);
  try {
    const response = await api("/api/control", {action, value, ...extra});
    working = false;
    customWB = false;
    render(response);
  } catch (error) {
    working = false;
    if (state) render(state);
    errorMessage(error.message);
  } finally {
    refresh();
  }
}

function photoButton(photo, source) {
  const button = document.createElement("button");
  button.setAttribute("aria-label", photo.name);
  button.title = photo.name;
  const placeholder = $("waiting").firstElementChild.cloneNode(true);
  const image = document.createElement("img");
  image.alt = "";
  image.loading = "lazy";
  image.decoding = "async";
  image.onerror = () => { image.hidden = true; };
  image.src = route(source, photo.id, "thumb");
  button.append(placeholder, image);
  button.onclick = () => openPhoto(photo, source);
  return button;
}

function addPhoto(photo) {
  const date = new Date(photo.date);
  const key = date.toDateString();
  if (!dateGroup || dateGroup.key !== key) {
    const section = document.createElement("section");
    const heading = document.createElement("h2");
    const today = new Date();
    const yesterday = new Date();
    yesterday.setDate(today.getDate() - 1);
    heading.textContent = key === today.toDateString() ? "今天" : key === yesterday.toDateString()
      ? "昨天" : new Intl.DateTimeFormat("zh-CN", {dateStyle: "long"}).format(date);
    const tiles = document.createElement("div");
    tiles.className = "tiles";
    section.className = "photo-date";
    section.append(heading, tiles);
    $("grid").append(section);
    dateGroup = {key, tiles};
  }
  dateGroup.tiles.append(photoButton(photo, medium));
}

async function gallery(reset) {
  const request = ++galleryRequest;
  const source = medium;
  if (reset) {
    offset = 0;
    dateGroup = undefined;
    $("grid").replaceChildren();
  }
  $("more").hidden = true;
  $("album-status").textContent = "加载照片…";
  try {
    const result = await api("/api/photos?medium=" + source + "&offset=" + offset);
    if (request !== galleryRequest) return;
    result.photos.forEach(addPhoto);
    offset += result.photos.length;
    $("more").hidden = !result.more;
    $("album-status").textContent = offset ? "" : "此存储没有可用照片";
  } catch (error) {
    if (request === galleryRequest) {
      $("album-status").textContent = error.message;
      $("more").textContent = "重试";
      $("more").hidden = false;
    }
    return;
  }
  $("more").textContent = "载入更多";
}

async function capturePhotos() {
  const selected = state.medium;
  const sources = selected === "both" ? ["internal", "sd"] : [selected === "sd" ? "sd" : "internal"];
  const matches = await Promise.all(sources.map(async source => {
    const result = await api("/api/photos?medium=" + source);
    return result.photos[0] && {photo: result.photos[0], source};
  }));
  if (selected !== state.medium) return;
  latest = matches.filter(Boolean).sort((a, b) => b.photo.date - a.photo.date)[0];
  const key = latest ? latest.source + latest.photo.id : "";
  if (key === latestKey) return;
  latestKey = key;
  $("latest-name").textContent = latest?.photo.name || "";
  $("latest-error").textContent = "";
  $("latest-open").hidden = !latest;
  $("waiting").hidden = Boolean(latest);
  if (latest) $("latest-image").src = route(latest.source, latest.photo.id, "preview");
  else $("latest-image").removeAttribute("src");
}

function show() {
  visible = location.hash === "#album" ? "album" : "capture";
  for (const tab of ["capture", "album"]) {
    if (visible === tab) $(tab + "-tab").setAttribute("aria-current", "page");
    else $(tab + "-tab").removeAttribute("aria-current");
  }
  session(paired);
  if (!paired) return;
  if (visible === "album") gallery(true);
  else {
    lastCatalog = -Infinity;
    refresh();
  }
}

function navigate(view) {
  if (visible !== view) location.hash = view === "album" ? "album" : "";
}

async function refresh() {
  if (refreshing || working || document.hidden) return;
  refreshing = true;
  const snapshot = revision;
  try {
    const response = await api("/api/state");
    if (snapshot !== revision) return;
    const newlyPaired = !paired;
    render(response);
    session(true);
    if (newlyPaired && visible === "album") gallery(true);
    if (visible === "capture" && performance.now() - lastCatalog >= 6500) {
      lastCatalog = performance.now();
      try {
        await capturePhotos();
      } catch (error) {
        $("latest-error").textContent = error.message;
      }
    }
  } catch {
    if (paired && snapshot === revision) $("connection").textContent = "等待机身响应";
  } finally {
    refreshing = false;
  }
}

const stage = $("photo-stage");
const pointers = new Map();
let currentPhoto;
let zoom = 1, imageX = 0, imageY = 0;

function fitted(image) {
  const ratio = Math.min(stage.clientWidth / image.naturalWidth, stage.clientHeight / image.naturalHeight);
  return [image.naturalWidth * ratio, image.naturalHeight * ratio];
}

function maxZoom(image) {
  const [width, height] = fitted(image);
  return Math.max(8, image.naturalWidth / width, image.naturalHeight / height);
}

function positionImage() {
  const image = currentPhoto?.shown;
  if (!image || !stage.clientWidth || !stage.clientHeight) return;
  const [width, height] = fitted(image);
  const limitX = Math.max(0, (width * zoom - stage.clientWidth) / 2);
  const limitY = Math.max(0, (height * zoom - stage.clientHeight) / 2);
  imageX = Math.max(-limitX, Math.min(limitX, imageX));
  imageY = Math.max(-limitY, Math.min(limitY, imageY));
  image.style.width = width + "px";
  image.style.height = height + "px";
  image.style.transform = `translate(calc(-50% + ${imageX}px), calc(-50% + ${imageY}px)) scale(${zoom})`;
  $("zoom-reset").textContent = Number(zoom.toFixed(1)) + "×";
  $("zoom-out").disabled = zoom <= 1;
  $("zoom-in").disabled = zoom >= maxZoom(image);
}

function changeZoom(next, startX = 0, startY = 0, endX = startX, endY = startY) {
  const image = currentPhoto?.shown;
  if (!image) return;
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

function showImage(record, image) {
  record.shown = image;
  $("image-layer").replaceChildren(image);
  positionImage();
}

function fullPhoto(record) {
  const image = new Image();
  record.full = image;
  image.alt = record.photo.name;
  $("resolution").textContent = "正在载入全分辨率…";
  $("retry-photo").hidden = true;
  image.onload = () => {
    if (currentPhoto !== record || record.full !== image) return;
    record.ready = true;
    showImage(record, image);
    $("resolution").textContent = `全分辨率 · ${image.naturalWidth} × ${image.naturalHeight}`;
  };
  image.onerror = () => {
    if (currentPhoto !== record || record.full !== image) return;
    $("resolution").textContent = record.shown ? "全分辨率载入失败 · 正在显示缩略图" : "全分辨率载入失败";
    $("retry-photo").hidden = false;
  };
  image.src = route(record.source, record.photo.id, "full");
}

function openPhoto(photo, source) {
  const record = {photo, source};
  currentPhoto = record;
  zoom = 1;
  imageX = imageY = 0;
  $("zoom-reset").textContent = "1×";
  $("zoom-out").disabled = true;
  $("zoom-in").disabled = true;
  $("image-layer").replaceChildren();
  $("dialog-name").textContent = photo.name;
  $("save-photo").href = route(source, photo.id, "original");
  $("save-raw").hidden = !photo.raw;
  if (photo.raw) $("save-raw").href = route(source, photo.id, "raw");
  $("photo-dialog").showModal();
  const thumb = new Image();
  thumb.alt = photo.name;
  thumb.onload = () => {
    if (currentPhoto === record && !record.ready) showImage(record, thumb);
  };
  thumb.src = route(source, photo.id, "thumb");
  fullPhoto(record);
}

stage.onpointerdown = event => {
  if (event.button !== 0 || event.target.closest("button") || pointers.size >= 2) return;
  stage.setPointerCapture(event.pointerId);
  pointers.set(event.pointerId, localPoint(event));
};
stage.onpointermove = event => {
  const old = pointers.get(event.pointerId);
  if (!old) return;
  const point = localPoint(event);
  pointers.set(event.pointerId, point);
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
stage.onlostpointercapture = event => pointers.delete(event.pointerId);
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
stage.onkeydown = event => {
  if (event.key === "+" || event.key === "=") changeZoom(zoom * 1.3);
  else if (event.key === "-") changeZoom(zoom / 1.3);
  else if (event.key === "0") changeZoom(1);
  else return;
  event.preventDefault();
};
new ResizeObserver(positionImage).observe(stage);

$("pair-form").onsubmit = async event => {
  event.preventDefault();
  $("pair-error").textContent = "";
  try {
    await api("/api/pair", {pin: $("pin").value});
    $("pin").value = "";
    refresh();
  } catch (error) {
    $("pair-error").textContent = error.message;
  }
};
$("iso").onclick = () => controlPanel("iso");
$("wb").onclick = () => controlPanel("wb");
$("desktop-camera").onclick = () => controlPanel("camera");
$("desktop-mode").onclick = () => controlPanel("mode");
$("close-controls").onclick = () => $("controls-dialog").close();
$("controls-dialog").onclose = () => { customWB = false; };
$("wb-custom").onsubmit = event => {
  event.preventDefault();
  setControl("wb", "custom-temperature", {temperature: Number($("temperature").value), tint: Number($("tint").value)});
};
$("capture-tab").onclick = $("back-capture").onclick = () => navigate("capture");
$("album-tab").onclick = $("desktop-album").onclick = () => navigate("album");
$("more").onclick = () => gallery(false);
for (const source of ["internal", "sd"]) $(source).onclick = () => {
  medium = source;
  for (const choice of ["internal", "sd"]) $(choice).setAttribute("aria-pressed", String(choice === source));
  gallery(true);
};
$("latest-open").onclick = () => { if (latest) openPhoto(latest.photo, latest.source); };
$("latest-image").onerror = () => { $("latest-error").textContent = "预览暂不可用，请打开相册重试"; };
$("close-photo").onclick = () => $("photo-dialog").close();
$("photo-dialog").onclose = () => {
  const record = currentPhoto;
  currentPhoto = undefined;
  if (record?.full && !record.ready) record.full.removeAttribute("src");
  $("image-layer").replaceChildren();
  pointers.clear();
};
$("retry-photo").onclick = () => { if (currentPhoto) fullPhoto(currentPhoto); };
$("zoom-out").onclick = () => changeZoom(zoom / 1.3);
$("zoom-in").onclick = () => changeZoom(zoom * 1.3);
$("zoom-reset").onclick = () => changeZoom(1);
window.addEventListener("hashchange", show);
show();
refresh();
setInterval(() => { if (paired) refresh(); }, 2200);
document.addEventListener("visibilitychange", () => { if (paired) refresh(); });
