// 25 in OpenSCAD 2021.01.
difference() {
    cube(3);
    group() {
        cube(1);
        translate([2, 2, 2]) cube(1);
    }
}
