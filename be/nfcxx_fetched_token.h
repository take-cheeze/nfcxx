/* Included by lexical.c (scripts/setup-pathb.sh), before the token caches' copy_curr_token.

   EDG saves tokens in caches (the body of a function in a class template, a declaration to scan again) and makes a new 128-byte token
   for each one it saves, also when the token comes out of another cache. The members of a class template are saved again in each of
   its instances, so a unit of eigen's tests had 8.4 million tokens, 1 GB, mostly copies of each other. Tokens in caches never
   change and are counted, so a cache can hold the token that is there already: fetched_token is that one. */
STATIC_THREAD a_shared_token *fetched_token; /* the token that was last taken from a cache or saved in one; it need not be the current one */

static INLINE a_boolean curr_token_is_fetched_token()
/*
Return TRUE if a copy of the current token would be the same as the cached
token that fetched_token refers to.  Everything that a copy records is
compared, so it does not matter what was done to the current token since that
token was fetched (e.g., an identifier that has been coalesced, or a constant
that was given a sequence number, differs).  The less common kinds of tokens
are never considered to be the same.
*/
{
  a_boolean                       result = FALSE;
  const an_immutable_cached_token *tok = fetched_token->ptr();

  if (tok != NULL && !fetch_pp_tokens && tok->is(curr_token) &&
      tok->get_starting_seq_number() == curr_token_sequence_number &&
      tok->get_ending_seq_number() == last_token_sequence_number_of_token &&
      memcmp((char *)tok->get_source_position(), (char *)&pos_curr_token,
             sizeof(a_source_position)) == 0
#if EXTRA_SOURCE_POSITIONS_IN_IL
      && memcmp((char *)tok->get_ending_source_position(),
                (char *)&end_pos_curr_token, sizeof(a_source_position)) == 0
#endif /* EXTRA_SOURCE_POSITIONS_IN_IL */
                                                                          ) {
    switch (curr_token) {
      case tok_identifier:
      case tok_ptr_to_member:
      case tok_decltype_construct:
        result = tok->is_identifier() &&
                 memcmp((char *)tok->get_symbol_locator(),
                        (char *)&locator_for_curr_id,
                        sizeof(a_symbol_locator)) == 0;
        break;
      case tok_cli_typeid:
      case tok_microsoft_asm:
      case tok_pending_ifc_expr:
      case tok_ifc_entity_ref:
      case tok_ifc_decl_ref:
      case tok_ifc_type_ref:
      case tok_ifc_param_ref:
      case tok_ifc_decl:
      case tok_ud_literal:
      case tok_unresolved_ud_literal:
        break;
      default:
        if (is_literal_constant_token(curr_token)) {
          result = tok->is_constant() &&
                   memcmp((char *)tok->get_constant(),
                          (char *)&const_for_curr_token,
                          sizeof(a_constant)) == 0;
        } else {
          result = tok->is_basic();
        }  /* if */
        break;
    }  /* switch */
  }  /* if */
  return result;
}  /* curr_token_is_fetched_token */
