#include "dag/scheduler.hpp"

// TODO(Member 2): Serialize claims and cancellation, propagate failures and account
// for every terminal consumer once. Check output eligibility on both consumption and
// production, passing detached handles back to the caller for release after unlock.
