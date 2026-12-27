// Functions whose first run says what no other candidate for their summary changes (tests/borrowck/search_runs.rb counts the runs).
#include <string>
struct Part {
  char *name;
  int kind;
};
struct Whole {
  Part a, b, c, d;
  Whole *next, *up, *down;
};
struct Named {
  std::string first, second, third;
};
struct Holder {
  Whole &whole;
};

// H and what it refers to are freed, so H is external memory whatever the candidates say of the other arguments, and the result has none
// of the buffers that FROM and LIKE hold.
std::string take(Holder *h, const Named &from, const Named &like) {
  delete &h->whole;
  delete h;
  std::string s = "taken";
  s += from.first;
  s += like.second;
  return s;
}

// What W holds is freed, so it has to be external memory whatever the candidates say of the result.
char *replace(Whole *w, const Whole *v) {
  delete[] w->b.name;
  w->b.name = nullptr;
  return v->c.name;
}

// The copy that the search is for: OUT gets the pointer FROM holds.
void copy_part(Part &out, const Part &from) {
  out.name = from.name;
  out.kind = from.kind;
}

int main() {
  Named named{"1", "2", "3"};
  std::string s = take(new Holder{*new Whole()}, named, named);
  char c[] = "c";
  Whole w = {};
  w.b.name = new char[4];
  w.c.name = c;
  Part p = {replace(&w, &w), 3}, q;
  copy_part(q, p);
  return s == "taken12" && q.kind == 3 && q.name == c ? 0 : 1;
}
