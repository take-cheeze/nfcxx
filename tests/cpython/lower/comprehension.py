def evens(xs):
    return [x for x in xs if x % 2 == 0]


x = "outer"
squares = [i * i for i in range(6)]
pairs = [(a, b) for a in range(3) for b in "xy" if a != 1]
table = {k: len(k) for k in ["one", "three", "five"]}
nested = [[r * c for c in range(3)] for r in range(3)]
result = (squares, pairs, table, nested, evens(squares), x, sum([v for v in table.values()]))
