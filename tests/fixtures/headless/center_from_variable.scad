// Only what lies below z = 0 is kept, so each shape counts only if centered.
module block(size, center = false) { cube(size, center = center); }
c = true;
intersection() {
    union() {
        block([2, 4, 6], center = c);                               // 24
        translate([10, 0, 0]) cylinder(6, 5, 5, c, $fn = 4);        // 150
        translate([30, 0, 0]) cube([2, 4, 6], center = 1);          // 0
        translate([40, 0, 0]) cylinder(6, 5, true, $fn = 4);        // 0
    }
    translate([-50, -50, -50]) cube([200, 200, 50]);
}
