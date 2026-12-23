// Redefines a builtin, for itself and for the files that include or use it.
module cube(a) { echo("lib cube", a); }
module lib_cube() { cube(5); }
