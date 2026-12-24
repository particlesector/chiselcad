// Evaluation: looking up, passing around and rebuilding long lists.
n = 50000;
v = [for (i = [0:n - 1]) (i * 7919) % n];

function sum(v, i = 0, a = 0) = i >= len(v) ? a : sum(v, i + 1, a + v[i]);
function count_even(v) = len([for (x = v) if (x % 2 == 0) x]);
function sorted(v) = len(v) <= 1 ? v : let (p = v[floor(len(v) / 2)]) concat(
    sorted([for (x = v) if (x < p) x]),
    [for (x = v) if (x == p) x],
    sorted([for (x = v) if (x > p) x]));

echo(sum(v), count_even(v));
s = sorted(v);
echo(s[0], s[n / 2], s[n - 1]);

points = [for (i = [0:n - 1]) [i, i * 2, i * 3]];
echo(sum([for (i = [0:n - 1]) points[i] * [1, 1, 1]]));
