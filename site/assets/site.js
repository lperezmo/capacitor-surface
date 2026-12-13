// Capacitor Surface site: pin table, copy buttons, and lazy loading of the 3D model.
// Shared state for grid3d.js lives on window.CS.
(function () {
  "use strict";

  // Matches firmware/include/config.h. Row 0 is the far edge (toward the knee),
  // column 0 the left edge.
  var CS = (window.CS = window.CS || {});
  CS.ROW_COLORS = ["#e5484d", "#f5a524", "#f2d21b", "#46a758", "#3e8ed0"];
  CS.COL_COLORS = ["#8e4ec6", "#9ba1a6", "#f4f4f4", "#8d5a3b", "#e93d82"];
  CS.ROW_PINS = [
    { g: 4, t: "T0", note: "far edge, toward the knee" },
    { g: 13, t: "T4" },
    { g: 14, t: "T6" },
    { g: 27, t: "T7" },
    { g: 32, t: "T9", note: "near edge, toward the hip" },
  ];
  CS.COL_PINS = [
    { g: 33, t: "T8", note: "left edge" },
    { g: 15, t: "T3", boot: true },
    { g: 2, t: "T2", boot: true },
    { g: 0, t: "T1", boot: true },
    { g: 12, t: "T5", boot: true, note: "right edge" },
  ];
  CS.highlight = null; // "r0".."r4", "c0".."c4" or null

  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }

  // ---------- pin table ----------
  var tbody = document.querySelector("#pinTable tbody");
  if (tbody) {
    var rows = [];
    var pinned = false; // a click keeps the strip lit after the page scrolls away
    var setOn = function (id) {
      CS.highlight = id;
      rows.forEach(function (r) {
        r.classList.toggle("on", r.dataset.id === id);
      });
    };
    var add = function (id, name, p, color) {
      var tr = el("tr");
      tr.dataset.id = id;
      var td1 = el("td");
      // The button gives keyboard and screen reader users the same jump as a click on the row.
      var btn = el("button", "pinbtn");
      btn.type = "button";
      btn.setAttribute("aria-label", "Show " + name + " on the 3D model");
      var tag = el("span", "tag");
      var dot = el("span", "dot");
      dot.style.background = color;
      tag.appendChild(dot);
      tag.appendChild(document.createTextNode(name + (p.note ? " (" + p.note + ")" : "")));
      btn.appendChild(tag);
      td1.appendChild(btn);
      tr.appendChild(td1);
      tr.appendChild(el("td", "num", "GPIO" + p.g));
      tr.appendChild(el("td", "num", p.t));
      var td4 = el("td");
      if (p.boot) td4.appendChild(el("span", "pill", "boot pin"));
      tr.appendChild(td4);
      tr.addEventListener("pointerenter", function () {
        pinned = false;
        setOn(id);
      });
      tr.addEventListener("pointerleave", function () {
        if (!pinned && CS.highlight === id) setOn(null);
      });
      btn.addEventListener("focus", function () {
        pinned = false;
        setOn(id);
      });
      btn.addEventListener("blur", function () {
        if (!pinned && CS.highlight === id) setOn(null);
      });
      var jump = function () {
        pinned = true;
        setOn(id);
        var m = document.getElementById("model");
        if (m) m.scrollIntoView();
        var st = document.getElementById("stage");
        if (st) st.focus({ preventScroll: true });
      };
      // A click on the button bubbles here too, so one listener covers both.
      tr.addEventListener("click", jump);
      rows.push(tr);
      tbody.appendChild(tr);
    };
    CS.ROW_PINS.forEach(function (p, i) {
      add("r" + i, "Row " + i, p, CS.ROW_COLORS[i]);
    });
    CS.COL_PINS.forEach(function (p, i) {
      add("c" + i, "Column " + i, p, CS.COL_COLORS[i]);
    });
  }

  // ---------- copy buttons ----------
  document.querySelectorAll(".codeblock").forEach(function (block) {
    var pre = block.querySelector("pre");
    if (!pre || !navigator.clipboard) return;
    var b = el("button", "copy", "Copy");
    b.type = "button";
    b.setAttribute("aria-label", "Copy the commands");
    b.addEventListener("click", function () {
      navigator.clipboard.writeText(pre.innerText.replace(/\n$/, "")).then(
        function () {
          b.textContent = "Copied";
          setTimeout(function () {
            b.textContent = "Copy";
          }, 1600);
        },
        function () {
          b.textContent = "Press Ctrl+C";
        },
      );
    });
    block.appendChild(b);
  });

  // ---------- lazy 3D ----------
  // three.js is about 150 KB gzipped, so it loads only when the model comes near.
  var started = false;
  function loadSeq(srcs, done) {
    if (!srcs.length) return done();
    var s = document.createElement("script");
    s.src = srcs[0];
    s.onload = function () {
      loadSeq(srcs.slice(1), done);
    };
    s.onerror = function () {
      loadSeq(srcs.slice(1), function () {
        done(srcs[0]);
      });
    };
    document.body.appendChild(s);
  }
  function start3d() {
    if (started) return;
    started = true;
    loadSeq(["assets/vendor/three.min.js", "assets/vendor/OrbitControls.js"], function () {
      loadSeq(["assets/grid3d.js"], function (failed) {
        var msg = document.getElementById("stageMsg");
        if (failed && msg) msg.textContent = "The 3D model could not load. Reload the page to try again.";
      });
    });
  }
  var model = document.getElementById("model");
  if (!model) return;
  if ("IntersectionObserver" in window) {
    var io = new IntersectionObserver(
      function (entries) {
        if (entries.some(function (e) { return e.isIntersecting; })) {
          io.disconnect();
          start3d();
        }
      },
      { rootMargin: "600px 0px" },
    );
    io.observe(model);
  } else {
    start3d();
  }
})();
