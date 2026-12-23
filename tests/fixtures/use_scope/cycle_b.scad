use <cycle_a.scad>
x = "b";
function fb(n) = n == 0 ? x : fa(n - 1);
module mb() { echo(x, fa(1)); }
