use <state.scad>
$z = 1;
state();
state($z = 2, $own = 5);
module in_module() { $z = 3; state(); }
in_module();
echo(len([for (i = [0:200]) item(i)]));
