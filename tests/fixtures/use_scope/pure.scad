// Assignments that give the same on each call.
$a = 1;
a = $a;
seeded = rands(0, 1, 2, 42);
list = [for (i = [0:3]) i * a];
f = function(x) x + a;
function pure(i) = [list[i], $a, f(i)];
module pure_module() {}
