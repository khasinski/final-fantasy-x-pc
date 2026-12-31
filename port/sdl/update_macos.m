/* macOS system TLS HTTPS GET via NSURLSession (Foundation.framework). */
#import <Foundation/Foundation.h>
#if !__has_feature(objc_arc)
#error "needs -fobjc-arc: the answer is used after the block that receives it"
#endif
#include "update.h"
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
