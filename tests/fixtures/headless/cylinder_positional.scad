// With $fn = 4 and h = 6 each volume is 4 * (r1^2 + r1*r2 + r2^2).
$fn = 4;
cylinder(6, 5, 3);                              // 196
translate([20, 0, 0]) cylinder(6, 5);           // 124 (r2 defaults to 1)
translate([40, 0, 0]) cylinder(6, 0, 5);        // 100
translate([60, 0, 0]) cylinder(6, 5, r = 2);    // 156 (r only fills in r2)
translate([80, 0, 0]) cylinder(6, 5, 3, d = 2); // 196 (d has nothing to fill in)
