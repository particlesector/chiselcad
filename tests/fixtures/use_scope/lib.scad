// A library with variables and helpers of its own.
use <nested.scad>
x = 5;
w = x + 1;
$fn = 33;
module show() { echo(x, w, $fn); }
module helper() { echo("lib"); }
module run() { helper(); }
module defaults(a = x) { echo(a); }
module children_of_lib() { x = 100; children(); }
module call_nested() { nested(); }
module both() { echo("lib both"); }
function h() = 1;
function k() = h();
function adder() = function(a) a + x;
function same() = "lib";
