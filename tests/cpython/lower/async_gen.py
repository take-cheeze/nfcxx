# async generators: async for, asend/athrow/aclose, awaits inside the body, and asyncio driving them.
import asyncio

log = []


async def ticker(n):
    try:
        for i in range(n):
            await asyncio.sleep(0)
            yield i * i
    finally:
        log.append("ticker closed")


async def echo():
    got = None
    while True:
        try:
            got = yield got
        except ValueError as e:
            got = "caught " + str(e)


async def consume():
    out = [v async for v in ticker(4)]
    async for v in ticker(10):
        if v > 10:
            break
        out.append(-v)
    e = echo()
    await e.asend(None)
    out.append(await e.asend("hi"))
    out.append(await e.athrow(ValueError("bad")))
    await e.aclose()
    out.append(await anext(ticker(3)))
    out.append(await anext(ticker(0), "default"))
    try:
        await anext(ticker(0))
    except StopAsyncIteration:
        out.append("stop")
    return out


async def raises():
    yield 1
    raise KeyError("k")


async def bad():
    try:
        async for _ in raises():
            pass
    except KeyError as e:
        return repr(e)


out = asyncio.run(consume())
out.append(asyncio.run(bad()))
g = ticker(2)
out.append(type(g).__name__)
import inspect
out.append(inspect.isasyncgen(g))
result = (out, log)
