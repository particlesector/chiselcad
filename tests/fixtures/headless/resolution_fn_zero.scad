// 311.8675 in OpenSCAD 2021.01: $fn = 0 falls back to $fa and $fs.
$fn = 8;
cylinder(r = 10, h = 1, $fn = 0);
