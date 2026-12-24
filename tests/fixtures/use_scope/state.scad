// Assignments that may give something else on each call.
printed = echo("run") 1;
caller = $z;
$own = 4;
own = $own;
table = [for (i = [0:9000]) i];
module state() { echo(caller, own, $own); }
function item(i) = [table[i], caller];
