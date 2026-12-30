# A Rails schema dump, as the application's db/schema.rb has it (tests/bc2cpp/mrbbc_attr_link_default.rb)
ActiveRecord::Schema[8.1].define(version: 2026_01_01_000000) do
  create_table "posts", force: :cascade do |t|
    t.string "title", null: false
    t.text "body"
    t.integer "rank", default: 0
    t.index ["title"], name: "index_posts_on_title"
  end

  create_table "drafts", force: :cascade do |t|
    t.string "title"
    t.integer "rank"
  end

  create_table "extra_notes", id: false, force: :cascade do |t|
    t.string "title"
  end
end
