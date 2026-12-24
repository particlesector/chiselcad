use <pure.scad>
echo(pure(1), pure(2));
$a = 7;
echo(pure(3), $a);
echo(pure(3, $a = 8));
