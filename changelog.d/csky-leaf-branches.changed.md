- csky: smaller and faster code: no frame pointer for a `noexcept` table, no `lr` save in leaves, `blz`-family
  branches; the mrbbc runtime always inlines its row accessors.
