/* macOS system TLS HTTPS GET via NSURLSession (Foundation.framework). */
#import <Foundation/Foundation.h>
#if !__has_feature(objc_arc)
#error "needs -fobjc-arc: the answer is used after the block that receives it"
#endif
#include "update.h"
#include "update_install.h"
#include <string.h>

int updateHttpsGet(const char *url, const char *userAgent, char *buf, size_t cap, size_t *outLen)
{
    if (!url || !userAgent || !buf || cap == 0 || !outLen) {
        return -1;
    }
    *outLen = 0;

    @autoreleasepool {
        NSString *urlStr = [NSString stringWithUTF8String:url];
        NSString *uaStr = [NSString stringWithUTF8String:userAgent];
        if (!urlStr || !uaStr) {
            return -1;
        }
        NSURL *nsUrl = [NSURL URLWithString:urlStr];
        if (!nsUrl || ![[nsUrl scheme] isEqualToString:@"https"]) {
            return -1;
        }

        NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = 5.0;
        cfg.timeoutIntervalForResource = 5.0;
        cfg.URLCache = nil;
        cfg.HTTPCookieStorage = nil;
        cfg.HTTPAdditionalHeaders = @{ @"User-Agent": uaStr, @"Accept": @"application/vnd.github+json" };

        NSURLSession *session = [NSURLSession sessionWithConfiguration:cfg];
        NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:nsUrl];
        req.HTTPMethod = @"GET";

        __block NSData *respData = nil;
        __block NSInteger statusCode = 0;
        __block NSError *respErr = nil;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);

        NSURLSessionDataTask *task = [session dataTaskWithRequest:req
                                                completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
            respErr = error;
            if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
                statusCode = ((NSHTTPURLResponse *)response).statusCode;
            }
            respData = data;
            dispatch_semaphore_signal(sem);
        }];
        [task resume];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(6 * NSEC_PER_SEC)));
        [session invalidateAndCancel];

        if (respErr || statusCode != 200 || !respData) {
            return -1;
        }
        NSUInteger n = [respData length];
        if (n == 0 || n > cap) {
            return -1;
        }
        memcpy(buf, [respData bytes], n);
        *outLen = (size_t)n;
        return 0;
    }
}

/* ---- for update_install.c ---- */

@interface FfxFetch : NSObject <NSURLSessionDataDelegate> {
@public
    UpdateSink sink;
    void *context;
    uint64_t total;
    int result;
    dispatch_semaphore_t done;
}
@end

@implementation FfxFetch
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task willPerformHTTPRedirection:(NSHTTPURLResponse *)response
        newRequest:(NSURLRequest *)request completionHandler:(void (^)(NSURLRequest *))handler
{
    (void)session; (void)task; (void)response;
    handler([request.URL.scheme isEqualToString:@"https"] ? request : nil);
}

- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveResponse:(NSURLResponse *)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))handler
{
    (void)session; (void)task;
    BOOL ok = [response isKindOfClass:[NSHTTPURLResponse class]] && ((NSHTTPURLResponse *)response).statusCode == 200;

    total = response.expectedContentLength > 0 ? (uint64_t)response.expectedContentLength : 0;
    result = ok ? 0 : -1;
    handler(ok ? NSURLSessionResponseAllow : NSURLSessionResponseCancel);
}

- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveData:(NSData *)data
{
    (void)session;
    [data enumerateByteRangesUsingBlock:^(const void *bytes, NSRange range, BOOL *stop) {
        if (self->result != 0 || self->sink(self->context, bytes, range.length, self->total) != 0) {
            self->result = -1;
            *stop = YES;
            [task cancel];
        }
    }];
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error
{
    (void)session; (void)task;
    if (error) {
        result = -1;
    }
    dispatch_semaphore_signal(done);
}
@end

int updateHttpsFetch(const char *url, const char *userAgent, UpdateSink sink, void *context)
{
    @autoreleasepool {
        NSURL *address = [NSURL URLWithString:[NSString stringWithUTF8String:url]];
        NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        FfxFetch *fetch = [[FfxFetch alloc] init];

        if (![address.scheme isEqualToString:@"https"]) {
            return -1;
        }
        cfg.timeoutIntervalForRequest = 20.0;       /* without any data */
        cfg.timeoutIntervalForResource = 1800.0;
        cfg.HTTPAdditionalHeaders = @{ @"User-Agent": [NSString stringWithUTF8String:userAgent] };
        fetch->sink = sink;
        fetch->context = context;
        fetch->result = -1;
        fetch->done = dispatch_semaphore_create(0);
        NSURLSession *session = [NSURLSession sessionWithConfiguration:cfg delegate:fetch delegateQueue:nil];
        [[session dataTaskWithURL:address] resume];
        dispatch_semaphore_wait(fetch->done, DISPATCH_TIME_FOREVER);
        [session finishTasksAndInvalidate];
        return fetch->result;
    }
}
