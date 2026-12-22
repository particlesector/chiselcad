// 1058.625 and 36 triangles in OpenSCAD 2021.01: 4 slices, from slices.
$fn = 100;
linear_extrude(10, twist = 45, slices = 4) square(10, center = true);
