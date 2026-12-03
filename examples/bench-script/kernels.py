"""The benchmark kernels in Lua and in PikaPython, and their expected values.

Every kernel is a function kernel(n) that returns a checksum; the two
language versions must do the same work. `game` is one simulated frame per n:
64 entities move, bounce and are tested against a player box.

PikaPython uses list.get()/set(): on the Foundation port `t[k]`, `len(list)`
and `for x in list` fault (0x80060001), see README.md."""

# name: (lua body, python body). Bodies define kernel(n).
KERNELS = {
    "loop": (
        """local function kernel(n)
  local i = 0
  while i < n do i = i + 1 end
  return i
end""",
        """def kernel(n):
    i = 0
    while i < n:
        i = i + 1
    return i"""),
    "arith": (
        """local function kernel(n)
  local i, a = 0, 0
  while i < n do
    a = (a + i * 3) % 4096
    i = i + 1
  end
  return a
end""",
        """def kernel(n):
    i = 0
    a = 0
    while i < n:
        a = (a + i * 3) % 4096
        i = i + 1
    return a"""),
    "float": (
        """local function kernel(n)
  local i, a = 0, 0.0
  while i < n do
    a = a * 0.5 + 1.5
    i = i + 1
  end
  return math.floor(a * 100 + 0.5)
end""",
        """def kernel(n):
    i = 0
    a = 0.0
    while i < n:
        a = a * 0.5 + 1.5
        i = i + 1
    return int(a * 100 + 0.5)"""),
    "call": (
        """local function add(a, b) return a + b end
local function kernel(n)
  local i, a = 0, 0
  while i < n do
    a = add(a, 1)
    i = i + 1
  end
  return a
end""",
        """def add(a, b):
    return a + b

def kernel(n):
    i = 0
    a = 0
    while i < n:
        a = add(a, 1)
        i = i + 1
    return a"""),
    "builtin": (
        """local abs = math.abs
local function kernel(n)
  local i, a = 0, 0
  while i < n do
    a = abs(0 - i)
    i = i + 1
  end
  return a
end""",
        """def kernel(n):
    i = 0
    a = 0
    while i < n:
        a = abs(0 - i)
        i = i + 1
    return a"""),
    "array": (
        """local function kernel(n)
  local t = {0, 0, 0, 0, 0, 0, 0, 0}
  local i = 0
  while i < n do
    local k = i % 8 + 1
    t[k] = t[k] + 1
    i = i + 1
  end
  return t[1] + t[8]
end""",
        """def kernel(n):
    t = [0, 0, 0, 0, 0, 0, 0, 0]
    i = 0
    while i < n:
        k = i % 8
        t.set(k, t.get(k) + 1)
        i = i + 1
    return t.get(0) + t.get(7)"""),
    "field": (
        """local function kernel(n)
  local o = {x = 0, v = 1}
  local i = 0
  while i < n do
    o.x = o.x + o.v
    i = i + 1
  end
  return o.x
end""",
        """class Obj:
    def __init__(self):
        self.x = 0
        self.v = 1

def kernel(n):
    o = Obj()
    i = 0
    while i < n:
        o.x = o.x + o.v
        i = i + 1
    return o.x"""),
    "alloc": (
        """local function kernel(n)
  local i, a = 0, 0
  while i < n do
    local t = {i, 1}
    a = a + t[2]
    i = i + 1
  end
  return a
end""",
        """def kernel(n):
    i = 0
    a = 0
    while i < n:
        t = [i, 1]
        a = a + t.get(1)
        i = i + 1
    return a"""),
    "new": (
        """local function new_obj(x)
  return {x = x, y = 2, vx = 3, vy = 4}
end
local function kernel(n)
  local i, a = 0, 0
  while i < n do
    local o = new_obj(1)
    a = a + o.x
    i = i + 1
  end
  return a
end""",
        """class Obj:
    def __init__(self):
        self.x = 1
        self.y = 2
        self.vx = 3
        self.vy = 4

def kernel(n):
    i = 0
    a = 0
    while i < n:
        o = Obj()
        a = a + o.x
        i = i + 1
    return a"""),
    "game": (
        """local function kernel(n)
  local es = {}
  for k = 0, 63 do
    es[k + 1] = {x = (k * 37) % 320, y = (k * 53) % 240, vx = k % 5 - 2, vy = k % 3 - 1}
  end
  local hits, f = 0, 0
  while f < n do
    local k = 1
    while k <= 64 do
      local e = es[k]
      local x = e.x + e.vx
      local y = e.y + e.vy
      if x < 0 or x >= 320 then e.vx = 0 - e.vx; x = x + e.vx end
      if y < 0 or y >= 240 then e.vy = 0 - e.vy; y = y + e.vy end
      e.x = x
      e.y = y
      if x < 176 and x + 16 > 144 and y < 136 and y + 16 > 104 then hits = hits + 1 end
      k = k + 1
    end
    f = f + 1
  end
  local s = hits
  for k = 1, 64 do s = s + es[k].x + es[k].y end
  return s
end""",
        """class Ent:
    def __init__(self):
        self.x = 0
        self.y = 0
        self.vx = 0
        self.vy = 0

def kernel(n):
    es = []
    k = 0
    while k < 64:
        e = Ent()
        e.x = (k * 37) % 320
        e.y = (k * 53) % 240
        e.vx = k % 5 - 2
        e.vy = k % 3 - 1
        es.append(e)
        k = k + 1
    hits = 0
    f = 0
    while f < n:
        k = 0
        while k < 64:
            e = es.get(k)
            x = e.x + e.vx
            y = e.y + e.vy
            if x < 0 or x >= 320:
                e.vx = 0 - e.vx
                x = x + e.vx
            if y < 0 or y >= 240:
                e.vy = 0 - e.vy
                y = y + e.vy
            e.x = x
            e.y = y
            if x < 176 and x + 16 > 144 and y < 136 and y + 16 > 104:
                hits = hits + 1
            k = k + 1
        f = f + 1
    s = hits
    k = 0
    while k < 64:
        e = es.get(k)
        s = s + e.x + e.y
        k = k + 1
    return s"""),
}


def reference(name: str, n: int) -> int:
    """The value kernel(n) must return."""
    if name in ("loop", "call", "field", "alloc", "new"):
        return n
    if name == "arith":
        a = 0
        for i in range(n):
            a = (a + i * 3) % 4096
        return a
    if name == "float":
        a = 0.0
        for _ in range(n):
            a = a * 0.5 + 1.5
        return int(a * 100 + 0.5)
    if name == "builtin":
        return max(n - 1, 0)
    if name == "array":
        return (n + 7) // 8 + n // 8
    es = [[(k * 37) % 320, (k * 53) % 240, k % 5 - 2, k % 3 - 1] for k in range(64)]
    hits = 0
    for _ in range(n):
        for e in es:
            x, y = e[0] + e[2], e[1] + e[3]
            if x < 0 or x >= 320:
                e[2] = -e[2]
                x += e[2]
            if y < 0 or y >= 240:
                e[3] = -e[3]
                y += e[3]
            e[0], e[1] = x, y
            if x < 176 and x + 16 > 144 and y < 136 and y + 16 > 104:
                hits += 1
    return hits + sum(e[0] + e[1] for e in es)
