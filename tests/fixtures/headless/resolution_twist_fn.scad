// 255.0681 and 204 triangles in OpenSCAD 2021.01: 25 slices, from $fn.
module m() { $fn = 100; linear_extrude(10, twist = -90) square(5); }
m();
