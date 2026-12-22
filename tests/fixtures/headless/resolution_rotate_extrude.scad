// 124.7077 in OpenSCAD 2021.01: 6 segments, from $fa.
module m() { rotate_extrude() translate([5, 0]) square(2); }
m($fa = 60, $fs = 1);
