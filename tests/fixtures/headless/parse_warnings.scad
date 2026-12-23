echo("hi");
linear_extrude(1) offset(delta = 1, radius = 3) square(4);
translate([1, 0, 0], 2) cube(1);
