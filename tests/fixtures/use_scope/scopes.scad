// Each file sees its own variables and definitions.
x = 9;
$fn = 8;
use <lib.scad>
module helper() { echo("main"); }
function h() = 2;
show();
show($fn = 4);
run();
helper();
echo(k(), h());
defaults();
children_of_lib() echo(x, $fn);
call_nested();
echo(adder()(1), x, w, $fn);
module local() { x = 77; show(); both(); }
module both() { echo("main both"); }
local();
