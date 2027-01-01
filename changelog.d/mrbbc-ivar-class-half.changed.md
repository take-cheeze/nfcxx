mrbbc: what an instance variable site knows of a class (the slot the class keeps the variable in) and the kept lookups of
class-level variables now hold while objects' variable lists grow and move; only the sites' own hits are dropped then. The
pinned Discourse world moved such lists about 6,500 times a round of 32 pages, and each move made every site look its
name up again: about 89,000 reads and 25,000 writes by name a round, now about 22,000 and 9,000.
