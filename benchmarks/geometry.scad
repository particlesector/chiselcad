// Geometry: booleans and 2D outlines with many facets.
$fn = 96;

difference() {
    linear_extrude(4) offset(2) hull() {
        square([60, 40]);
        translate([70, 20]) circle(20);
    }
    for (x = [4:8:60], y = [4:8:40])
        translate([x, y, -1]) cylinder(h = 6, r = 2.5);
}
translate([0, 60, 0]) linear_extrude(4) minkowski() {
    difference() {
        square(40);
        translate([10, 10]) square(20);
    }
    circle(3);
}
translate([70, 60, 0]) minkowski() {
    cube([20, 20, 5]);
    sphere(2, $fn = 32);
}
