- bc2cpp: a native method whose every return is its receiver (`RGSS::Rect#set`) answers that receiver's exact class,
  so a call on the result of `rect.set(...)` is direct (`BC2CPP_NATIVE_SELF_RESULTS=0` turns it off).
