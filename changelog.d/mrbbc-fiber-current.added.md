- mrbbc supports `Fiber.current`, preserving identity across nested resumes and
  GC, including a stable root fiber that cannot be resumed.
