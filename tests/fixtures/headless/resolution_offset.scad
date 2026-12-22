// An 8-sided corner arc and one from $fa = 45 are the same.
module m() { linear_extrude(1) offset(r = 3) square(4); }
m($fa = 45, $fs = 0.1);
