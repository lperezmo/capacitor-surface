// Copy buttons on the code blocks.
(function () {
  "use strict";
  document.querySelectorAll(".code .copy").forEach(function (btn) {
    btn.addEventListener("click", function () {
      var text = btn.parentElement.querySelector("pre").innerText.replace(/\s+$/, "") + "\n";
      var done = function (msg) {
        btn.textContent = msg;
        setTimeout(function () { btn.textContent = "Copy"; }, 1600);
      };
      if (navigator.clipboard && window.isSecureContext) {
        navigator.clipboard.writeText(text).then(function () { done("Copied"); }, function () { done("Copy failed"); });
      } else {
        done("Select and copy");
      }
    });
  });
})();
