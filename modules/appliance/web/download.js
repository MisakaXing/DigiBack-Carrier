/* Progressive enhancement. Without these capabilities the anchor remains a normal download. */
(() => {
  "use strict";
  const link = document.getElementById("share-download");
  const status = document.getElementById("download-status");
  if (!link || !status || !window.fetch || !window.AbortController ||
      !window.ReadableStream || !window.URL?.createObjectURL || !window.Blob) return;
  const ua = navigator.userAgent || "";
  // On iOS/iPadOS and Safari, hand off during the original gesture to the native Downloads UI.
  if (/iPad|iPhone|iPod/.test(ua) || (navigator.platform === "MacIntel" && navigator.maxTouchPoints > 1) ||
      (/Safari\//.test(ua) && !/(Chrome|Chromium|Edg)\//.test(ua))) return;
  const mib = 1024 * 1024, max = 24 * mib;
  const src = Number(link.dataset.sourceBytes);
  if (Number.isFinite(src) && (src < 2 * mib || src > max)) return;
  let busy = false, nativeNext = false;
  link.addEventListener("click", async e => {
    if (nativeNext || e.defaultPrevented || e.button !== 0 || e.metaKey || e.ctrlKey || e.shiftKey || e.altKey) return;
    if (busy) { e.preventDefault(); return; }
    e.preventDefault();
    busy = true;
    link.setAttribute("aria-busy", "true");
    const url = link.href, ctrl = new AbortController();
    let gone = false, idle;
    const tick = () => { clearTimeout(idle); idle = setTimeout(() => ctrl.abort(), 12000); };
    const checkLive = response => {
      if (response.status === 404 || response.status === 410) { gone = true; throw Error("expired"); }
    };
    try {
      tick();
      status.textContent = "正在准备下载…";
      const h = await fetch(url, {method:"HEAD", cache:"no-store", signal:ctrl.signal});
      checkLive(h);
      const size = Number(h.headers.get("Content-Length")), tag = h.headers.get("ETag");
      if (h.status !== 200 || !Number.isSafeInteger(size) || size < 2*mib || size > max ||
          h.headers.get("Accept-Ranges") !== "bytes" || !/^"[a-f0-9]{64}"$/.test(tag || "")) throw Error("native");
      let received = 0, lastPercent = -1;
      const pieces = await Promise.all([0,1,2].map(async i => {
        const start = Math.floor(size*i/3), end = Math.floor(size*(i+1)/3)-1;
        const r = await fetch(url, {headers:{Range:`bytes=${start}-${end}`,"If-Range":tag},
                                     cache:"no-store",signal:ctrl.signal});
        checkLive(r);
        if (r.status !== 206 || r.headers.get("Content-Range") !== `bytes ${start}-${end}/${size}` ||
            r.headers.get("ETag") !== tag || Number(r.headers.get("Content-Length")) !== end-start+1 ||
            !r.body?.getReader) throw Error("range");
        const output = new Uint8Array(end-start+1), reader = r.body.getReader();
        let pos = 0;
        while (true) {
          const {done,value} = await reader.read();
          if (done) break;
          if (pos + value.byteLength > output.length) throw Error("length");
          output.set(value,pos); pos += value.byteLength; received += value.byteLength; tick();
          const percent = Math.floor(received*100/size);
          if (percent !== lastPercent) { status.textContent = `正在下载 ${percent}%`; lastPercent = percent; }
        }
        if (pos !== output.length) throw Error("incomplete");
        return output;
      }));
      const objectURL = URL.createObjectURL(new Blob(pieces,{type:"application/zip"}));
      const a = document.createElement("a"); a.href = objectURL; a.download = "DigiBack-Photos.zip";
      document.body.append(a); a.click(); a.remove();
      setTimeout(() => URL.revokeObjectURL(objectURL), 60000);
      nativeNext = true;
      status.textContent = "已交给浏览器保存；未开始时可再点一次普通下载。";
    } catch (_) {
      ctrl.abort();
      if (gone) status.textContent = "共享已结束，请在机身重新共享。";
      else {
        nativeNext = true;
        status.textContent = "已切换为普通下载；未开始时可再点一次。";
        // Direct navigation to the attachment; never intercept or replay the original link.
        window.location.assign(url);
      }
    } finally {
      clearTimeout(idle); busy = false; link.removeAttribute("aria-busy");
    }
  });
})();
