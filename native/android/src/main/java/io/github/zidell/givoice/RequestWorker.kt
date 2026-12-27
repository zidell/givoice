package io.github.zidell.givoice

import okhttp3.Call
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.Closeable
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.Future
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit

// One session per operation. Cancellation can race both creation and execution of the call.
internal class Exchange {
    companion object {
        private val client by lazy {
            OkHttpClient.Builder().followRedirects(false).retryOnConnectionFailure(false)
                .readTimeout(60, TimeUnit.SECONDS).callTimeout(75, TimeUnit.SECONDS).build()
        }
    }

    @Volatile private var call: Call? = null
    @Volatile var cancelled = false
        private set

    fun cancel() {
        cancelled = true
        call?.cancel()
    }

    fun read(request: Request, timeoutSeconds: Long = 75): String {
        val next = client.newCall(request)
        next.timeout().timeout(timeoutSeconds, TimeUnit.SECONDS)
        call = next
        try {
            check(!cancelled)
            return next.execute().use { response ->
                if (!response.isSuccessful) throw ServiceFailure(response.code)
                checkNotNull(response.body).string()
            }
        } finally {
            call = null
        }
    }
}

// Owned by the main thread. VoiceIme keeps its intentional continuous queue separately.
internal class RequestWorker : Closeable {
    private val executor = ThreadPoolExecutor(1, 1, 10, TimeUnit.SECONDS, ArrayBlockingQueue(1))
        .apply { allowCoreThreadTimeOut(true) }
    private var task: Future<*>? = null
    private var exchange: Exchange? = null

    fun execute(work: (Exchange) -> Unit) {
        cancel()
        val operation = Exchange()
        exchange = operation
        task = executor.submit { work(operation) }
    }

    fun cancel() {
        exchange?.cancel()
        exchange = null
        task?.cancel(true)
        task = null
        executor.queue.clear()
    }

    override fun close() {
        cancel()
        executor.shutdownNow()
    }
}
