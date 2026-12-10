# 1.0

first cpp version
- introduced transposition table
- introduced null move pruning


# 1.1 aspiration window
Note to self (from stockfish) 

| Aspect | Fail high (`bestValue >= beta`) | Fail low (`bestValue <= alpha`) |
|---|---|---|
| What you know | Some move scores at least beta: a lower bound | All moves score at most alpha: an upper bound |
| What you need | Confirm the bound; widen beta up | Find the real score and best move |
| Re-search depth | `rootDepth - failedHighCnt` (shrinks on each fail high) | Full `rootDepth` (`failedHighCnt = 0`) |
| Window change | Widen beta toward `bestValue + delta` | Set `beta = alpha`, then widen alpha down |

