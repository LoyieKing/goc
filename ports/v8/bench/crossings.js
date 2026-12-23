// ns per operation for operations that cross between generated code and C++.
function t(name, n, f) {
  f(n >> 4);
  let best = 1e9;
  for (let k = 0; k < 7; k++) {
    let a = performance.now(); f(n); let b = performance.now();
    best = Math.min(best, (b - a) * 1e6 / n);
  }
  print(name.padEnd(34) + best.toFixed(2));
}
let sink = 0;
t("no crossing (loop)", 3e7, n => { let s = 0; for (let i = 0; i < n; i++) s += i & 3; sink += s; });
t("leaf C call (Math.pow)", 1e7, n => { let s = 0; for (let i = 0; i < n; i++) s += Math.pow(i, 1.5); sink += s; });
t("leaf C call (Math.tanh)", 1e7, n => { let s = 0; for (let i = 0; i < n; i++) s += Math.tanh(i * 1e-7); sink += s; });
let big = {}; for (let i = 0; i < 2000; i++) big["k" + i] = i;
t("runtime (Object.keys of dict)", 3e3, n => { for (let i = 0; i < n; i++) sink += Object.keys(big).length; });
t("C++ builtin (Date.UTC)", 5e6, n => { for (let i = 0; i < n; i++) sink += Date.UTC(2020, 1, i & 15); });
t("API callback (performance.now)", 5e6, n => { for (let i = 0; i < n; i++) sink += performance.now(); });
let re = /a(b+)c/, str = "xxabbbcxx";
t("regexp exec, short", 3e6, n => { for (let i = 0; i < n; i++) sink += re.exec(str).index; });
let a3 = [3, 1, 2];
t("JS->C++->JS (JSON toJSON)", 1e6, n => { let o = { toJSON() { return 1; } }; for (let i = 0; i < n; i++) sink += JSON.stringify(o).length; });
t("JS->C++->JS (JSON.parse reviver)", 3e5, n => { for (let i = 0; i < n; i++) sink += JSON.parse("[1,2]", (k, v) => v).length; });
