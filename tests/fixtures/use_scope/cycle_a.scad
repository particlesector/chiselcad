use <cycle_b.scad>
x = "a";
function fa(n) = n == 0 ? x : fb(n - 1);
module ma() { echo(x); mb(); }
ma();
echo(fa(3), fa(4));
