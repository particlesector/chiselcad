// Evaluation: many function calls, in tail position and not.
function fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2);
function gcd(a, b) = b == 0 ? a : gcd(b, a % b);
function count(n, i = 0) = i >= n ? i : count(n, i + 1);

echo(fib(23));
echo(len([for (a = [1:200], b = [1:200]) if (gcd(a, b) == 1) a]));
echo(count(300000));
